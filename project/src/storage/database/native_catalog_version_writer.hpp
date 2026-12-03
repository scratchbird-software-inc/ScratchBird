// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "careful_write.hpp"
#include "catalog_name_envelope.hpp"
#include "catalog_record_codec.hpp"
#include "filespace_page_zero.hpp"
#include "native_catalog_leaf_page.hpp"
#include "transaction_inventory_writer.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace scratchbird::storage::database {

// SEARCH_KEY: SB_CATALOG_SINGLE_WRITER (owner Q36 = 1, 2026-11-09). ONE CATALOG
// WRITER PER DATABASE AT A TIME: the caller serializes every call into this
// file (WriteCatalogSuccessorVersion, WriteCatalogInsertVersions,
// AdvanceCatalogRoot), as it serializes the transaction inventory writer.
//
// Why: each writer reads the pages it changes, checks them (conflicts,
// duplicate rows, objects and names, room), then writes them. Nothing holds
// the pages between the read and the write: a second writer in that window
// would pass the same checks against the same images (two creates of one name
// would both commit, leaving a database that does not open, with no winner),
// and its whole-page write would replace the first writer's page. The
// careful-write plan notices a changed preimage only page by page, after
// earlier pages may already be written; it is not a lock.
//
// What the rule stands in for: FirebirdSQL keeps concurrent writers apart with
// short physical latches on pages in its shared page cache (exclusive to
// write, shared to read; latch coupling down the tree; a reader that finds its
// key moved by a split follows the right sibling; precedence in the cache
// orders the disk writes), and logical conflicts are settled by record
// versions (MGA), not by latches. These writers have no page cache: they write
// straight to the file. Catalog changes are DDL and rare, so one writer at a
// time costs little here.
//
// To be rebuilt with the page manager (owner, 2026-11-09): per-page write
// latches in the server process (one process owns a database), readers
// without latches (whole-page seal checked, retried on a torn read: no waits
// on read paths), right-sibling following for splits, write order from
// precedence in the page cache; tests will then choose the method. When that
// lands, this rule and every SB_CATALOG_SINGLE_WRITER note in the .cpp go.
//
// SEARCH_KEY: SB_CATALOG_VERSION_WRITER
// In-place writes, step W3a (owner Q20 = 1; Q23 = 1, 2026-11-08). A
// transaction writes the successor version of an existing catalog row (an
// update, or a drop: a successor whose metadata says deleted) into a catalog
// leaf of the database file, in place, through a CarefulWriteSink. The
// transaction's state word in the in-place inventory decides its visibility;
// nothing is published.
//
// Leaves keep their whole-page SHA-256 seal (Q23 = 1): each change rewrites
// the whole page, whose image before the change is the plan's preimage. A
// torn page fails its seal and is refused on read until repaired.
//
// Placement: the predecessor's page when the successor fits there (one write,
// the successor and the predecessor's forward link together); otherwise
// another base leaf of the relation that the relation's head already reaches
// (the successor first, back link to its predecessor; then the predecessor's
// page with the forward link, which readers treat as a hint). Readers group a
// row's versions across every leaf the head reaches, so neither placement
// changes an index. When no reached leaf has room the write is refused
// relation_full: new leaves and index cells come with W3b.
//
// Conflicts (FirebirdSQL prepare_update; MGA: only write-write blocks). Over
// the row's versions, newest first: one by this transaction is the base; one
// by a transaction still in progress refuses write_conflict (no waiting); a
// rolled-back or dead one is passed over; a committed one is the base. The base
// must be the version the caller's snapshot saw, else update_conflict. A
// dropped base refuses row_deleted.
//
// Generations and epochs never run ahead of the catalog root: a successor's
// metadata catalog_generation and schema, security and resource epochs are at
// most the root's current values (refused ahead_of_catalog_root; a name row's
// resource epoch, the epoch its keys were derived under, is exempt); a runtime
// authority binding's own catalog_generation and security_epoch equal its
// metadata's, so the security reader's rule (never above the root) holds. The root is
// rewritten in place only after the changing transaction commits (owner Q24 =
// 1); a crash between that COMMIT and the rewrite then loses only the
// invalidation, never leaves a committed row the security reader refuses.
//
// Not here: inserts (WriteCatalogInsertVersions below, W3b-1a);
// localized-name records, whose envelope binds the page and slot placement
// chooses (W3b-1b); waiting; backing out dead versions (sweep).
enum class CatalogVersionWriteError : std::uint8_t {
  none,
  invalid_request,         // malformed binding or request; nothing read
  read_only_database,      // the SBSYS002 read-only flag; nothing read
  io_failure,              // a read failed; nothing written
  invalid_inventory,       // the transaction chains do not read and check
  invalid_catalog,         // a catalog page does not read, decode or bind
  transaction_not_active,  // the transaction is not in progress in the TIP
  read_only_transaction,   // the transaction began read-only
  row_not_found,
  write_conflict,          // a newer version (insert: a row carrying the object) by another transaction in progress
  update_conflict,         // the base is not the version the caller saw
  row_deleted,             // the base is a drop
  invalid_successor,       // the new metadata cannot follow the base
  ahead_of_catalog_root,   // a generation or epoch above the catalog root's
  transaction_not_committed,  // AdvanceCatalogRoot: the named transaction has not committed
  root_regression,         // AdvanceCatalogRoot: generation not the next, or an epoch lowered
  // (Retired, owner Q224 = yes, 2026-11-15: name_record_unsupported, never
  // produced since name successors (N4a). Not persisted, sent on a wire or
  // pinned numerically; the later values are renumbered.)
  relation_full,           // no reached leaf has room
  duplicate_row,           // insert: the row UUID or version UUID is already in the relation (or the batch)
  duplicate_object,        // insert: a committed or own row of the relation (or the batch) carries the object UUID
  invalid_insert,          // insert: the metadata cannot be a first version by this transaction
  index_full,              // insert: the index leaf the key reaches has no room (splits come with W3b-3)
  invalid_role,            // insert: the record kind does not belong in the relation (startup verifier rules)
  invalid_name,            // insert: a name entry's profiles, keys or collision policy do not resolve or agree
  duplicate_name,          // insert: a committed or own active entry already holds the name in its scope
  plan_refused,            // the careful-write plan refused before any write
  write_failed,            // a write or sync failed after one was attempted
  resource_exhausted,
  name_tree_full,          // insert: the name tree leaf a name row's cell reaches has no room (splits: W3b-3)
  // SB_CATALOG_NEW_PAGES (W3b-3a, owner Q30 = 1): a new page was needed and
  // the request carries no further caller-issued identity for one.
  new_pages_exhausted,
  filespace_full,          // a new page was needed and the allocation map has no free slot
  // (Retired, owner Q217 = yes, 2026-11-15: cascade_versions_exhausted, SB_NATIVE_NAME_CASCADE
  // N4b's "too few cascade_versions identities", never returned since
  // SB_NATIVE_NAME_ROW_V4. The values were never persisted or sent; the later
  // values are renumbered.)
  // SB_AUDIT_CATALOG_METADATA_CHANGE (W3b-2b): a definition (system-table) row
  // version that does not cite a catalog.metadata_change event of its own
  // transaction (in the same request, or already written by that transaction).
  unaudited_change,
  // SB_NATIVE_COMMENT_RELATION (owner Q82 = 1, 2026-11-13): insert: a live
  // comment already holds the (target, language): committed, this
  // transaction's own, or earlier in the request.
  duplicate_comment,
  // SB_NATIVE_COMMENT_TREE: the comment tree leaf a comment row's cell reaches
  // has no room and no page can be added.
  comment_tree_full,
  // SB_NATIVE_COMMENT_TARGET (owner 2026-11-13, Q86, Q87 = 1): a comment
  // insert or edit whose target is not a live definition in this
  // transaction's view: no such row, a committed drop, another transaction's
  // uncommitted create, or this transaction's own drop.
  missing_target,
  // SB_CATALOG_DEPENDENT_CASCADE: a drop has fully dependent rows to drop
  // with it and the request carries too few dependent_versions identities
  // (result.cascade_needed says how many).
  dependent_versions_exhausted,
  // SB_CATALOG_OWN_VERSION_REPLACE (owner Q88 = 1): removing a replaced
  // version's tree cell would leave a non-root B-tree leaf empty, which the
  // page codec refuses (no leaf merge yet); nothing written.
  tree_leaf_emptied,
  // SEARCH_KEY: SB_NATIVE_NAME_KEY_EXCEEDS_PAGE_CAPACITY (owner Q225 = yes,
  // 2026-11-15): insert or successor: a name row's cell in a name tree (its
  // key: the scope, profile and own-lane key; or its UUID-to-name key) is
  // longer than a name-tree page admits for one cell (a quarter of the page,
  // the same bound create reports as
  // DATABASE.CREATE_NAME_KEY_EXCEEDS_PAGE_CAPACITY); nothing written. (Was:
  // invalid_insert for an insert, invalid_successor for a successor.)
  name_key_exceeds_page_capacity,
  // SEARCH_KEY: SB_NATIVE_NAME_LAST_NAME (owner Q227, 2026-11-15: "you can
  // not delete the last name but you can drop the sqlobject itself, which
  // removes the last name"). A successor that drops (deleted, or lifecycle
  // dropped / archived) a name entry of an object with no other live entry
  // in this transaction's view, or that drops a name vector; nothing written.
  // Only the object's drop removes them (SB_NATIVE_NAME_DROP_CASCADE). (Was:
  // written; startup then refused, missing_default_name.)
  object_last_name,
  // SEARCH_KEY: SB_NATIVE_NAME_DEFAULT_IN_USE (owner Q235 = 1, 2026-11-15: no
  // auto-promotion). A successor that drops an entry marked
  // default_for_language or default_for_object (as this transaction sees it)
  // while the object has other names; the default must be moved first.
  // object_last_name takes precedence for an only name. Nothing written.
  default_name_in_use,
  // SEARCH_KEY: SB_NATIVE_NAME_DEFAULT_INDEX (owner Q228 revisited, Q259,
  // 2026-11-16). An insert or successor that marks an entry default for its
  // (object, language) - or the object default - while another live entry of
  // the object holds that default, committed or this transaction's own (or an
  // earlier row of the request); another transaction's in-progress entry
  // that holds it, or whose row's committed version holds it, is a
  // write_conflict with that transaction instead (unique-index semantics:
  // if that transaction rolls back, its committed default stands). Nothing
  // written.
  duplicate_default_name,
  // SEARCH_KEY: SB_NATIVE_NAME_LANGUAGE_READ_ONLY (owner Q250, 2026-11-16: a
  // name row's language is set at insert and read-only; "ALTER SCHEMA x SET
  // NAME y" changes only the text). A successor whose entry language differs
  // from its base's; nothing written.
  name_language_read_only,
  // SEARCH_KEY: SB_NATIVE_NAME_DEFINITION_LOCK (owner Q247 = yes,
  // 2026-11-16: every name drop, default switch and add also updates the
  // object's definition row, a successor that changes nothing else, so two
  // transactions changing an object's names collide write-write there). A
  // name entry insert for an object whose definition this request does not
  // insert, or an entry successor that drops it or changes its default flags,
  // while this transaction has written no version of the object's definition
  // row; nothing written. (A rename does not need it: owner Q226.)
  definition_not_locked,
  // SEARCH_KEY: SB_PART_B_S6_NAME_ADMISSION (owner 2026-11-22/23): insert or successor: a name entry's raw_name_text is
  // refused by the engine's one text rule (core/catalog/catalog_identifier_text_rule.hpp), one code per cause; nothing is
  // written. "" is a valid name and is not refused. (Was: every such text, and "", invalid_name.)
  name_too_long,         // more than kCatalogNameCapacityBytes (4096) bytes
  name_contains_nul,     // a U+0000 byte
  name_invalid_utf8,     // not canonical UTF-8
  name_null,             // the NULL name (a null pointer with a nonzero size)
};
const char* CatalogVersionWriteErrorName(CatalogVersionWriteError error) noexcept;

// SEARCH_KEY: SB_CATALOG_WRITER_PAGE_CACHE (owner Q190, Q191, 2026-11-14:
// "can we not use buffers and cache to improve the performance? It will be
// more than the tests that encounter this problem"). The decoded catalog pages
// a writer has read: catalog leaves (page type 6) and catalog B-tree pages,
// each with the exact image it was decoded from, keyed by page number. A
// writer still reads every page it needs through its sink; it reuses a decode
// only when the image it has just read is byte-for-byte the cached one (a
// decode depends on the image alone), so a page another writer changed, a
// torn page, or a page reused for something else is decoded afresh. Nothing
// is entered that was not read back from the sink: an image a write intends
// is never cached. MGA visibility and every refusal are the decoder's, as
// without the cache.
// Bounded: at most maximum_pages entries, least recently used evicted; each
// holds one page image and its decode (about three page sizes). Not shared
// between threads without the caller's own exclusion beyond the internal
// mutex each call takes (SB_CATALOG_SINGLE_WRITER: one catalog writer per
// database). A caller that keeps one per open database (binding.page_cache)
// keeps decodes across writes; a write given none uses one of its own, for
// that write's passes only.
// SEARCH_KEY: SB_CATALOG_WRITER_PAGE_CACHE_MEMORY (owner Q196 = 1,
// 2026-11-15): no change now. The cache's memory is ordinary heap, outside
// BoundedAllocator / NativeStorageMemory accounting. Once an open-database
// writer object exists, the cache moves under engine memory accounting there,
// sized by maximum_base_pages (the default of 1024 entries, about 24 MiB at
// 8 KiB pages, is below the 4096 leaves a first-fit scan may visit).
class CatalogWriterPageCache {
 public:
  explicit CatalogWriterPageCache(std::size_t maximum_pages = 1024);
  ~CatalogWriterPageCache();
  CatalogWriterPageCache(const CatalogWriterPageCache&) = delete;
  CatalogWriterPageCache& operator=(const CatalogWriterPageCache&) = delete;
  std::size_t size() const noexcept;
  std::size_t maximum_pages() const noexcept;
  std::size_t hits() const noexcept;
  std::size_t misses() const noexcept;
  void Clear() noexcept;
  struct Impl;
  Impl& impl() noexcept { return *impl_; }

 private:
  std::unique_ptr<Impl> impl_;
};

struct CatalogVersionWriterBinding {
  core::platform::Uuid database_uuid;
  // Page-zero root kind 2 (the catalog) or 8 (the feature catalog).
  disk::FilespaceRootReference catalog_root;
  // Page-zero root kind 4 (the first transaction-state page).
  disk::FilespaceRootReference state_root;
  // AdvanceCatalogRoot only: page-zero root kinds 6 and 7, the configuration
  // and security route roots, which repeat the catalog root's generation and
  // epochs. Named, they are brought to the new values after the catalog root.
  std::optional<disk::FilespaceRootReference> configuration_root, security_root;
  // The SBSYS002 read-only flag, from the caller's verified open.
  bool read_only_database = false;
  disk::CarefulWriteBarrierPolicy barrier_policy = disk::CarefulWriteBarrierPolicy::trust_forced_writes;
  // SB_CATALOG_NEW_PAGES (W3b-3a): page-zero root kind 3, the allocation map,
  // from which a write that needs a new page allocates it. Absent: no new
  // pages (a write that needs one is refused relation_full / index_full).
  std::optional<disk::FilespaceRootReference> allocation_root;
  // NEW (growth S3): the filespace's allocation index (null = OLD: every new page loads the whole chain). Not owned.
  scratchbird::storage::page::AllocationMapIndex* allocation_index = nullptr;
  // Bounds on what one write reads.
  std::size_t maximum_chain_pages = 4096;
  std::size_t maximum_index_pages = 4096;
  std::size_t maximum_base_pages = 4096;
  // SB_CATALOG_WRITER_PAGE_CACHE: the caller's page cache for this database,
  // kept across writes; null: each write uses its own (see the class).
  CatalogWriterPageCache* page_cache = nullptr;
};

// SB_CATALOG_NEW_PAGES (W3b-3a, owner Q30 = 1). The caller-issued identities
// (UUIDv7) of pages a write may add, used in order; unused ones are not
// consumed. A page a write adds is the system's: its allocation record has no
// creator, and so does a new tree page; a new base leaf carries no creator by
// its format. Each is allocated, durably, before the write's own plan, and
// written before anything points to it. Allocation happens only after every
// check a refusal can come from has passed; a crash, or a failure, after an
// allocation and before the write leaves an allocated page nothing reaches:
// wasted space (owner Q17 = 1), never a page something reaches unwritten.
struct CatalogNewPageIdentity {
  core::platform::Uuid page_uuid, allocation_uuid;
};

struct CatalogVersionRequest {
  core::platform::u16 role = 0;  // relation role 1..7 in the catalog root
  core::platform::u64 transaction_order = 0;
  core::platform::Uuid transaction_uuid;
  core::platform::Uuid row_uuid;
  // The version the caller's snapshot saw: the newest committed version, or
  // this transaction's own newest.
  core::platform::Uuid predecessor_version_uuid;
  // The new version's identity, a UUIDv7 the caller issued. Unused when the
  // successor replaces this transaction's own name or comment version in
  // place (SB_CATALOG_OWN_VERSION_REPLACE, owner Q88 = 1).
  core::platform::Uuid version_uuid;
  // Creator fields name this transaction; row UUID, object UUID and kind are
  // the predecessor's; definition_version is the predecessor's plus one.
  core::catalog::CatalogMetadataVersion metadata;
  // SB_NATIVE_NAME_TREES (N4a): present iff the record is a localized name.
  // The payload preserves the base version's identity
  // (CatalogNamePayloadPreservesIdentity); a deleted version carries lifecycle
  // dropped and, for an entry, the retiring transaction; an entry's keys, path
  // and collisions are checked as an insert's are. Its envelope is encoded
  // where the version is placed, like an insert's. The base version's cells in
  // the name trees are stamped with this transaction (owner Q42) and a version
  // that is not a drop gets its own cells, in the same careful-write plan. A
  // name whose entry other names' paths run through cannot yet be renamed or
  // dropped (invalid_successor; the cascade is N4b).
  // N4b (SB_NATIVE_NAME_CASCADE) supersedes that last sentence: see below.
  std::optional<core::catalog::CatalogNamePayload> name;
  // SEARCH_KEY: SB_NATIVE_NAME_CASCADE (N4b), since SB_NATIVE_NAME_ROW_V4
  // (owner Q157 = 1, Q158 = 1, 2026-11-14): a name change (rename, drop, a
  // default_for_language or vector default change) writes this successor
  // only; no other entry stores its path or its path's display. A change that
  // would leave a live entry this transaction sees without a path (an unnamed
  // or ambiguous scope) is invalid_successor, before any write.
  // SEARCH_KEY: SB_NATIVE_NAME_CONFLICT_WRITE_WRITE_ONLY (owner Q226,
  // 2026-11-15): a name write conflicts with another transaction in progress
  // only write-write on the same name row (write_conflict) or by name-key
  // uniqueness in a scope (another transaction's in-progress entry with the
  // same own-lane key in the same scope, profile, language lane and
  // collision group: write_conflict); paths are checked in this
  // transaction's view only. (Was, SB_NATIVE_NAME_PATH_CONFLICT_BREAK, owner
  // Q212: another transaction's entry in progress whose path walked in one
  // ending of this transaction and not in the other was a write_conflict with
  // it; before that, whose path the change moved, or broke where a lookup
  // reached a changed name.)
  // (Was: every live entry whose path ran through the changed name got a
  // successor version in the same write, with its regenerated
  // full_path_lookup_key, path_component_count and UUID-to-name display
  // components, from caller-issued cascade_versions identities; too few was
  // cascade_versions_exhausted.)
  // SB_NATIVE_NAME_PATH_CONFLICT (owner Q47 = 1, 2026-11-11): a path is
  // resolved over the names this transaction sees (a name another
  // transaction is changing is seen as its committed version). (The rest of
  // this note and the next are superseded by owner Q226 above; kept as
  // history.) Writing an
  // entry whose path makes a lookup that a name row another transaction is
  // changing decides (that object's vector, its entry marked
  // default_for_language in the path's language, or the entry its vector
  // names as default, old or new version) is a write_conflict with that
  // transaction. Another transaction's entry in progress whose path does not
  // resolve in this view conflicts when its path's lookups reach a name this
  // request changes.
  // SB_NATIVE_NAME_PATH_CONFLICT_BREAK (owner Q212, 2026-11-15) relaxes Q47:
  // an entry and another transaction's name change, both in progress,
  // conflict only when the entry's path walks in one ending of that change
  // and not in the other (the change breaks it, or it walks only once the
  // change commits), whichever was written first. A rename, or a default
  // change that leaves the path walking, no longer conflicts. (Was: any
  // lookup the path makes that the other transaction's row decides.)
  // SEARCH_KEY: SB_CATALOG_DEPENDENT_CASCADE (owner 2026-11-13, Q86, Q87 = 1).
  // The identities (UUIDv7, caller-issued) of the drop versions a definition
  // drop writes for its fully dependent rows (today: its live comments), used
  // in order: dependent class by class (comments first), row-UUID order within
  // a class. Unused ones are not consumed; too few is
  // dependent_versions_exhausted with result.cascade_needed, before any write.
  std::vector<core::platform::Uuid> dependent_versions;
  // SB_CATALOG_NEW_PAGES: when no reached base leaf has room, the version goes
  // on a new base leaf, reached by a cell for this version in the relation's
  // row-UUID tree (which otherwise indexes a row's first version only).
  std::vector<CatalogNewPageIdentity> new_pages;
  // SEARCH_KEY: SB_NATIVE_NAME_DEFAULT_SWITCH (owner Q228 revisited,
  // 2026-11-16: "A default switch updates TWO entry rows"). A name entry
  // successor may carry a second entry successor of the same object, written
  // in the same careful-write plan and checked together: the old default's
  // flag cleared and the new one's set (AS DEFAULT), or default_for_object
  // moved to another language's default entry (SET DEFAULT LANGUAGE). Each
  // row is found and conflict-checked as the request's own (write_conflict,
  // update_conflict, row_deleted); neither may be a drop. The default index,
  // the paths and the collision rules see both new versions at once, so the
  // object never lacks or doubles a default in between. (Without it, clearing
  // then setting would leave the paths below without a component, and setting
  // then clearing would hold two defaults: each refused alone.)
  struct PairedName {
    core::platform::Uuid row_uuid, predecessor_version_uuid, version_uuid;
    core::catalog::CatalogMetadataVersion metadata;
    core::catalog::CatalogNamePayload name;
  };
  std::optional<PairedName> paired;
};

struct CatalogVersionWriteResult {
  CatalogVersionWriteError error = CatalogVersionWriteError::invalid_request;
  NativeCatalogLeafError leaf_error = NativeCatalogLeafError::none;  // detail of invalid_catalog / invalid_successor
  page::TipPageError inventory_error = page::TipPageError::none;    // detail of invalid_inventory
  std::optional<core::platform::u64> blocker_order;                  // write_conflict
  core::platform::Uuid base_version_uuid;                            // the base found (update_conflict detail)
  core::platform::u64 page_number = 0;         // the page the successor was written to
  core::platform::u64 forward_link_page = 0;   // the predecessor's page (same as page_number for one write)
  core::platform::u64 row_version = 0;
  disk::CarefulWriteError write_error = disk::CarefulWriteError::none;
  disk::BoundedIoResult io{};  // the failing sink call, if any
  core::platform::u32 writes = 0, syncs = 0;
  // A write or sync was attempted and failed: the file holds a prefix of the
  // planned writes.
  bool attempted = false;
  // WriteCatalogInsertVersions: the request row a refusal concerns (unset for
  // a refusal of the insert's cascade, which concerns the request as a whole).
  std::optional<std::size_t> failed_row;
  // SB_CATALOG_NEW_PAGES: the pages allocated for this write, in the order of
  // the request's new_pages identities they took. Set also when the write
  // then failed: those pages are allocated and unreached (wasted, Q17 = 1).
  std::vector<core::platform::u64> allocated_pages;
  // On dependent_versions_exhausted, how many identities the drop needs.
  // (Was also, SB_NATIVE_NAME_CASCADE: `cascaded`, the entries' versions the
  // name cascade wrote, and the count on cascade_versions_exhausted; retired
  // by SB_NATIVE_NAME_ROW_V4, owner Q157 = 1.)
  std::size_t cascade_needed = 0;
  // SB_CATALOG_DEPENDENT_CASCADE: the dependent rows' drop versions a
  // definition drop wrote (row, version), in the order their identities were
  // used; on dependent_versions_exhausted, cascade_needed says how many.
  std::vector<std::pair<core::platform::Uuid, core::platform::Uuid>> dependents;
  // SB_CATALOG_OWN_VERSION_REPLACE (owner Q88 = 1): the version the
  // successor wrote (the request's version_uuid, or, when it replaced this
  // transaction's own version in place, that version's UUID) and whether it
  // replaced.
  core::platform::Uuid version_uuid;
  bool replaced = false;
  bool ok() const noexcept { return error == CatalogVersionWriteError::none; }
};

CatalogVersionWriteResult WriteCatalogSuccessorVersion(disk::CarefulWriteSink& sink,
                                                       const CatalogVersionWriterBinding& binding,
                                                       const CatalogVersionRequest& request) noexcept;

// SEARCH_KEY: SB_CATALOG_INSERT_WRITER
// In-place writes, step W3b-1a. A transaction inserts the first versions of
// new catalog rows, in one or more relations, in place, through the same
// CarefulWriteSink and the same read of each relation as
// WriteCatalogSuccessorVersion (the transaction's state word decides
// visibility; nothing is published).
//
// Placement: each row goes on the first base leaf the relation's head already
// reaches that has room (an unindexed relation has exactly one, its head),
// rows of one request accumulating on the pages they share. An indexed
// relation's row also gets a cell in the index leaf whose key range holds its
// key (the 16 bytes of the row UUID, then row and version UUIDs, as the create
// keys them), at the key's position: with low-key separators an insert inside
// a leaf's range changes only that leaf. No page is added: relation_full when
// no reached base leaf has room, index_full when the index leaf the key reaches
// has none (new leaves and splits come with W3b-3).
//
// Order (owner Q23 = 1, what is pointed to before what points to it): every
// changed base leaf is written before every changed index leaf; each page is
// one whole-page sealed write whose image as read is the plan's preimage.
//
// A row is a first version: definition_version 1, created by this
// transaction, not deleted, not cluster-scoped, generations and epochs within
// the catalog root's. Its row and version UUIDs are new to the relation and to
// the request (duplicate_row); its object UUID is carried by no other row of
// the relation whose creator committed or is this transaction, nor by another
// row of the request (duplicate_object); a row carrying it whose creator is
// another transaction still in progress refuses write_conflict with that
// transaction's order (no waiting; if it rolls back the object can be
// inserted). A rolled-back or dead insert leaves its row and cell in place;
// readers return nothing for it, and sweep removes it.
//
// Relations (invalid_role), as the startup verifiers place records: the names
// relation (role 2) holds exactly the localized-name records; audit evidence
// is in role 6; database, schema and filespace records in role 1; inline
// private-key policies in role 3. A database record is never inserted.
//
// SEARCH_KEY: SB_CATALOG_NAME_INSERT (in-place writes W3b-1b-1; owner Q32 = 1:
// the native name writer is admitted). A localized-name row carries its name
// vector or entry in `name` and an empty metadata payload; the payload becomes
// the resident envelope (CATALOG_NAME_RESIDENT_ENVELOPE_V1), encoded once the
// row is placed, binding the page's database and filespace, the page, slot,
// storage generation, row version 1 and this transaction, as readers rebuild
// it. The name must agree with its metadata (CatalogNamePayloadMatchesMetadata).
// An entry's keys are checked as startup checks them: its dialect profile and
// that profile's identifier profile (role 5, active, as this transaction sees
// them) and CheckCatalogIdentifierLookupKeys; case-fold and quoted supplements
// are refused (invalid_name). SB_NATIVE_NAME_TREES: when page zero carries the
// name trees (kinds 22 and 23), every inserted name row gets its cells in the
// same careful-write plan: one in the authoritative tree per entry, one in the
// UUID-to-name tree per name row; a leaf without room is name_tree_full
// (splits come with W3b-3). Its path must walk (SB_NATIVE_NAME_PATH) over the
// names this transaction sees and the request's own (invalid_name); its keys
// are derived under its identifier profile (SB_NATIVE_NAME_ROW_V4: the row
// stores the raw text only; was: its stored full_path_lookup_key and
// path_component_count had to be the one the rule resolved). Collisions
// (SB_NAME_COLLISION_ORDER, the order
// startup verification applies): the entry's vector names a policy descriptor
// whose body binds the object's class to a group. Another entry of a different
// object in the same scope and identifier profile, under the same body and
// group, with lane order 0, holds the name if its newest version neither
// rolled back nor died is committed and active, or this transaction's own
// (duplicate_name); is another transaction's in progress (a create, rename or
// drop: write_conflict with its order); is committed dropped or archived (the
// name is free). Two entries of one class in one scope and identifier profile
// under different policy bodies refuse invalid_name (startup's
// conflicting_policy). The vector an entry names is found in the request or
// the names relation.
//
// Per request only: that a new object's vector and default entry exist and
// agree with its definition, and that a drop takes all three, are
// transaction-level rules owed by the caller (a transaction may write them in
// several requests).
//
// Not here: name successors (rename, drop: W3b-1b-2); the catalog-change audit
// event (W3b-2); new pages (W3b-3).
// (Since: successors and new pages are written; see WriteCatalogSuccessorVersion
// and SB_CATALOG_NEW_PAGES. The audit event is still W3b-2.)
//
// SB_NATIVE_NAME_CASCADE (owner Q48 = 1, 2026-11-11), since
// SB_NATIVE_NAME_ROW_V4 (owner Q157 = 1): the request's names may change which
// name a stored entry's path uses (an entry marked default_for_language for an
// existing object, in a language whose entries fell back to its vector's
// default). Nothing else is written: paths are walked at read. An entry left
// without a path (a second default in one language makes its scope ambiguous)
// is invalid_name, in this transaction's view only
// (SB_NATIVE_NAME_CONFLICT_WRITE_WRITE_ONLY, owner Q226, 2026-11-15; was,
// SB_NATIVE_NAME_PATH_CONFLICT_BREAK, owner Q212: also a write_conflict with
// another transaction's entry in progress whose path they broke or made walk,
// and for each inserted entry whose path another transaction's change in
// progress broke or made walk; before that, move or break, and Q47's
// write_conflict for any lookup a changing row decides). (Was: each stored entry they moved got a successor
// version in the same write, from this request's cascade_versions; too few
// was cascade_versions_exhausted with result.cascade_needed.)
struct CatalogInsertRow {
  core::platform::u16 role = 0;  // relation role 1..7 in the catalog root
  core::platform::Uuid row_uuid;
  core::platform::Uuid version_uuid;  // a UUIDv7 the caller issued
  core::catalog::CatalogMetadataVersion metadata;
  std::optional<core::catalog::CatalogNamePayload> name;  // present iff a localized-name record
};
struct CatalogInsertRequest {
  core::platform::u64 transaction_order = 0;
  core::platform::Uuid transaction_uuid;
  std::vector<CatalogInsertRow> rows;
  // (Was: cascade_versions, identities for the cascaded versions,
  // SB_NATIVE_NAME_CASCADE; retired by SB_NATIVE_NAME_ROW_V4.)
  // SB_CATALOG_NEW_PAGES: when no reached base leaf of an indexed relation has
  // room for a row, it goes on a new base leaf.
  std::vector<CatalogNewPageIdentity> new_pages;
};
CatalogVersionWriteResult WriteCatalogInsertVersions(disk::CarefulWriteSink& sink,
                                                     const CatalogVersionWriterBinding& binding,
                                                     const CatalogInsertRequest& request) noexcept;

// SEARCH_KEY: SB_NATIVE_COMMENT_INSERT (owner Q77 = 2, Q79 = 1, Q81 = 1,
// Q82 = 1; 2026-11-13). A localized-comment row (record kind
// localized_comment, subtype localized_comment, payload schema 65678: the
// comment UUID, the target object, the language constant and the text) goes in
// the comments relation (role 7) and nowhere else, and role 7 takes nothing
// else (invalid_role). It is inserted and changed through these writers like
// any catalog row (placement, the row-UUID index, new pages, the careful-write
// order and MGA's single-version rules are the same), with these rules:
//  - one live comment per (target, language): an insert whose pair a live
//    comment holds (newest version neither rolled back nor dead, not a drop)
//    is refused duplicate_comment when that version is committed or this
//    transaction's own (or an earlier row of the request has the pair), and
//    write_conflict with its creator when another transaction's is in
//    progress; a dropped comment's pair is free again;
//  - a successor (an edit, or a drop) keeps the comment UUID, the target and
//    the language (invalid_successor otherwise); only the text changes;
//  - comment rows are data (owner Q79 = 1, as name rows are, Q50): neither an
//    insert nor a successor cites a catalog.metadata_change event;
//  - SB_NATIVE_COMMENT_TREE: when page zero carries the comment tree (kind 24;
//    a component fixture may have none), each new comment version gets a cell
//    keyed target16 | language16 in the same careful-write plan, and a
//    successor stamps its base version's cell with this transaction (as the
//    name trees, owner Q42); the duplicate check takes its candidates from
//    the tree's (target, language) range, as the name collision check does
//    (SB_NATIVE_NAME_PROBE).
// (Superseded 2026-11-13 by SB_NATIVE_COMMENT_TARGET and
// SB_CATALOG_DEPENDENT_CASCADE below: the writer now checks the target and
// drops a definition's comments with it. The earlier text read: "Not checked
// here (rules the engine-API caller owes, as a name's object is): that the
// target object exists when the comment is written, and that its comments are
// dropped with it.") Startup verification still refuses a database holding a
// live comment whose target is not a live definition (missing_target). The
// engine-API COMMENT ON path that will call these is not wired here.
//
// SEARCH_KEY: SB_NATIVE_COMMENT_TARGET (owner 2026-11-13: metadata behaves
// like ordinary rows under MGA; Q86: comments are fully dependent on their
// target; Q87 = 1: only a drop of the target conflicts with a comment change).
// A comment insert, and a comment edit (a successor that is not a drop), names
// a target that is a live definition in this transaction's view: a row of a
// relation other than the names (role 2) and the comments (role 7) carrying
// the target as its object, as startup's missing_target check reads it. Per
// such row, newest version first, rolled-back and dead versions passed over:
//  - this transaction's own version decides: not a drop, the target lives; its
//    drop refuses missing_target (a comment on what this transaction dropped);
//  - another transaction's in-progress drop is a write_conflict with it (in
//    FirebirdSQL the comment is a blob in the target's RDB$RELATIONS row, so
//    the comment and the drop write one row);
//  - another transaction's in-progress version that is not a drop (an ALTER,
//    or its uncommitted create) does not conflict (Q87 = 1: different rows);
//    the version below it decides, as this transaction's snapshot sees it;
//  - a committed version decides: not a drop, the target lives; a drop
//    refuses missing_target.
// A row of the same insert request carrying the target (not a name or a
// comment) is this transaction's own live definition. A conflict on any row
// carrying the target wins; else a live one admits; else missing_target. A
// comment drop does not check its target. Another transaction's uncommitted
// create of the target is missing_target, not a conflict (owner Q89 = 1,
// 2026-11-13). (Earlier note: "the implementing AI's reading of snapshot
// visibility, not an owner ruling"; now ruled.)
//
// SEARCH_KEY: SB_CATALOG_DEPENDENT_CASCADE (owner 2026-11-13, Q86, Q87 = 1).
// Fully dependent rows go with their definition: a successor that drops a
// definition (metadata deleted; any record but a name row or a comment row)
// writes, in the same careful-write plan, a drop version of each of the
// target's dependent rows still live, class by class (a general hook keyed by
// dependent class; comments are the only class now: triggers, indexes and
// constraints of a table come later). For comments: every comment row whose
// (target, language) tree cells carry the target's 16-byte prefix (every row
// of role 7 without the tree; nothing without a role-7 relation). Per row,
// rolled-back and dead versions passed over:
//  - any version by another transaction still in progress (its insert, edit
//    or drop) refuses the whole drop write_conflict with that transaction,
//    nothing written (MGA: only write-write blocks; no lock, no wait);
//  - newest this transaction's own, not a drop (its uncommitted comment):
//    replaced in place by its drop (owner Q88 = 1, 2026-11-13;
//    SB_CATALOG_OWN_VERSION_REPLACE below); it uses no dependent identity.
//    (Superseded note, step4-open2 round 1: "refused invalid_successor,
//    nothing written. OPEN (an owner ruling is pending): ... that version's
//    tree cell would be stamped by its own creator, which the B-tree cell
//    codec refuses (superseding > creator); the writer already cannot write a
//    successor of its own uncommitted comment ... nor of its own uncommitted
//    name row".)
//  - newest committed, not a drop: a drop version follows it (the base's metadata with this transaction as creator, the
//    next definition version, generation the larger of the base's and the
//    request's, lifecycle dropped, status retired, retired by this
//    transaction; the comment payload unchanged), checked as any successor
//    (FollowsAs, the catalog root's bounds), placed as successors are, its
//    base's tree cell stamped with this transaction (no new cell for a drop);
//  - newest already a drop: nothing.
// Its identities are the request's dependent_versions. Every refusal (a
// conflict, too few identities, no room and no page to add) comes before any
// write; the dependent rows' leaves are written with the definition's (every
// page carrying a forward link after every other leaf), every tree page after
// every leaf.
//
// SEARCH_KEY: SB_CATALOG_OWN_VERSION_REPLACE (owner Q88 = 1, 2026-11-13).
// A transaction's successor of its OWN uncommitted version of a name row or a
// comment row replaces that version in place, as FirebirdSQL overwrites a
// record version the same transaction created (the prior state serving only
// savepoint undo, which this writer does not keep). It applies wherever a
// successor's base is this transaction's own name or comment version: a
// request's successor, the name cascade's moved entries (successor and insert
// paths), and a definition drop's own comments. Definition rows keep
// appending own successors (their relations have no tree cells to stamp).
// Format choice (a), not (b): the record is rewritten in its slot on its page
// (one whole-page sealed write) keeping its version UUID, row_version, links
// and definition_version (one more than its committed predecessor's, as the
// visibility reader checks a resident chain); the request is checked as the
// successor of the replaced version (definition_version one more), and its
// version_uuid (and a cascade or dependent identity) is unused:
// result.version_uuid is the version written, result.replaced says so.
// Because the version UUID is kept, the relation's row-UUID cell (keyed by row
// and version) and the committed predecessor's forward link stay valid, and a
// comment edit's tree cell (key target | language, which an edit cannot
// change) stays as it is. (b), keeping the earlier record marked superseded,
// would need a row-format marker and a verifier rule that do not exist; the
// lease readers require exactly one tree cell per non-dropped name or
// comment version.
// Tree cells: the replaced version's cells (a name's, both trees; a comment's
// when the replacement is a drop) are removed and written FIRST, as a plan of
// their own (removal-only images of the pages as read), then the main plan
// (leaves, then tree pages with the new version's cells). A crash between
// leaves the own version without cells, which the lease readers admit only
// because its creator did not commit; the old cells never outlive the old
// contents. An own insert then dropped leaves its row with one version, the
// drop (definition_version 1), and no tree cell; its row-UUID index cell
// stays. A rollback leaves the committed predecessor (if any) visible again:
// its cell's stamp by the rolled-back transaction is void.
// SB_CATALOG_OWN_VERSION_MOVE (owner Q263 = 1, 2026-11-18): a replacement
// that does not fit its page moves to another page (a new base leaf when none
// has room): the base's row leaves its page, which is written after the page
// now holding the version; the version's row-UUID and comment-tree cells, when
// it has them, are retargeted; its name-tree cells are rebuilt as for any
// replacement. Only the transaction's own uncommitted version moves. (Was:
// refused relation_full, "moving it would leave its version UUID on two pages
// between writes".) Refusals: removing a cell that would empty a non-root tree
// leaf is tree_leaf_emptied (the codec refuses an empty non-root leaf; there
// is no leaf merge), before any write. Startup refuses a name or comment row with two versions by one
// transaction (cohort reader: own_version_repeated).
//
// SEARCH_KEY: SB_AUDIT_CATALOG_METADATA_CHANGE (W3b-2b). Every definition
// (system-table) row version a transaction writes, an insert's or a
// successor's, a drop included, cites (audit_uuid) a catalog.metadata_change
// event that transaction wrote: in the same request, or stored with that
// transaction as creator. Otherwise unaudited_change, before any write. Name
// rows (role 2) are data (owner, Q50) and are not bound; the event row is its
// own anchor; an event is immutable: a successor of an audit_evidence row is
// refused (invalid_successor). Writer enforcement is the implementing AI's
// reading of Q50, announced to the owner without objection (2026-11-11).
//
// WriteCatalogChangeEvent writes a transaction's event: one row in role 6
// through the insert path, its metadata the create's construction intent row's
// owner, owning schema and parent, its catalog generation the catalog root's;
// the identities, engine, event time (from the time service, never derived)
// and actor are the caller's. Q49 = 1: policy decision not_evaluated, no policy
// generation.
struct CatalogChangeEventRequest {
  core::platform::u64 transaction_order = 0;
  core::platform::Uuid transaction_uuid;
  core::platform::Uuid event_uuid, row_uuid, version_uuid, engine_uuid;
  core::platform::u64 event_time_utc_us = 0;
  std::optional<core::platform::TypedUuid> actor_uuid;
  std::vector<CatalogNewPageIdentity> new_pages;
};
CatalogVersionWriteResult WriteCatalogChangeEvent(disk::CarefulWriteSink& sink, const CatalogVersionWriterBinding& binding,
                                                  const CatalogChangeEventRequest& request) noexcept;

// SEARCH_KEY: SB_CATALOG_ROOT_ADVANCE (owner Q24 = 1, 2026-11-08). After a
// transaction that changed the catalog has committed (its state word says
// committed), the catalog root page is rewritten in place: catalog_generation
// becomes the next, and each epoch the caller names may rise, never fall.
// FirebirdSQL's post-commit deferred work, not part of the commit: a crash
// between COMMIT and this rewrite loses only the invalidation (the caches it
// serves live in the server process), because no committed version may carry
// a generation or epoch above the root's (WriteCatalogSuccessorVersion refuses
// ahead_of_catalog_root). The root keeps no history: no predecessor page and
// no predecessor digest are written (the checkpoint-era history link is drift,
// like the allocation map's, Q22 = 1). The page keeps its whole-page seal
// (Q23 = 1), and every byte the rewrite changes (generation and epochs, the
// empty predecessor, the seal) lies in the page's first 512-byte unit, so
// only that unit is written, its image as read the preimage: with
// sector-atomic writes a crash leaves the old root or the new one. A tear
// inside the unit fails the seal, and with it every catalog read, until
// repaired.
// The configuration and security route roots (page-zero kinds 6 and 7) repeat
// the generation and epochs; three pages cannot change at once, so the
// catalog root, which every reader uses, is written first and each route root
// after it, one unit each. A crash between them leaves route roots that lag
// the catalog root, which open verification admits; the next advance brings
// them level. A route root ahead of the catalog root is refused.
struct CatalogRootAdvanceRequest {
  // The committed transaction whose catalog changes this publishes.
  core::platform::u64 transaction_order = 0;
  core::platform::Uuid transaction_uuid;
  core::platform::u64 catalog_generation = 0;  // the root's current plus one
  core::platform::u64 schema_epoch = 0, security_epoch = 0, resource_epoch = 0;  // each at least the root's
};
struct CatalogRootAdvanceResult {
  CatalogVersionWriteError error = CatalogVersionWriteError::invalid_request;
  page::TipPageError inventory_error = page::TipPageError::none;
  core::platform::u64 previous_generation = 0;
  disk::CarefulWriteError write_error = disk::CarefulWriteError::none;
  disk::BoundedIoResult io{};
  core::platform::u32 writes = 0, syncs = 0;
  bool attempted = false;
  bool ok() const noexcept { return error == CatalogVersionWriteError::none; }
};
CatalogRootAdvanceResult AdvanceCatalogRoot(disk::CarefulWriteSink& sink, const CatalogVersionWriterBinding& binding,
                                            const CatalogRootAdvanceRequest& request) noexcept;

// SEARCH_KEY: SB_CATALOG_ROOT_COUNTERS_READ (S4g part 1, owner agreed 2026-12-05). The catalog root's counters, read O(1): ONE page read
// (the root page, whole-page seal and header binding verified, nothing else read), read-only (no plan, no write, no sync). They are the
// root as it stands NOW (the latest committed advance, AdvanceCatalogRoot), not a view under any transaction's snapshot: the root keeps no
// history. `resource_epoch` is the root's own value: ZERO means "no resource activation yet" (the native create writes the root at 0).
struct CatalogRootCountersResult {
  CatalogVersionWriteError error = CatalogVersionWriteError::invalid_request;
  core::platform::u64 catalog_generation = 0, schema_epoch = 0, security_epoch = 0, resource_epoch = 0;
  core::platform::u32 pages_read = 0;  // 1 on success: the contract the tests count
  disk::BoundedIoResult io{};
  bool ok() const noexcept { return error == CatalogVersionWriteError::none; }
};
CatalogRootCountersResult ReadCatalogRootCounters(disk::CarefulWriteSink& sink, const CatalogVersionWriterBinding& binding) noexcept;

}  // namespace scratchbird::storage::database
