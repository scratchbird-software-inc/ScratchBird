// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0
#pragma once

// SEARCH_KEY: SB_NATIVE_SERVED_DATABASE_FACTS (thin-slice S3e, plan 38 sections 1 and 2f; owner Q238 = 1).
//
// The server-set native marker. An immutable value the database loop (sb-db-loop) publishes after the read-only
// verification and the transaction-store Restart, and the SERVER hands to OpenServedEngine. A handle that carries
// it is a handle on a verified, served NATIVE database; a handle that does not (every sb_engine_open caller) refuses
// a native file (DATABASE.OPEN_NATIVE_RUNTIME_PENDING, owner Q285).
//
// Like the Q113 policy pack root it is process-local state: never serialized, never taken from a client, a parser,
// an SBLR operand or a request option. Every statement context a handle issues carries the HANDLE's pointer
// (AcquireStatementContextReceipt overwrites whatever the caller put there). Copies of the context share it
// (shared_ptr to const).
//
// What it is NOT: authority. It records what the file said at open time. The TIP horizons are the values the
// Restart stored/read back at open; once transactions begin (S4) they are history, not the live horizons.
// Nothing here grants access; authorization still receives user + role + SBLR/UUID/data and nothing else.

#include "../../storage/disk/filespace_page_zero.hpp"
#include "../../transaction/mga/transaction_inventory.hpp"
#include "../../transaction/mga/row_version.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace scratchbird::core::resources { class UnicodeNormalizationData; class UnicodeCollationData; struct ResourceSeedArtifact; }

namespace scratchbird::engine::internal_api {

// SEARCH_KEY: SB_NATIVE_TEXT_DEFAULTS (text-defaults slice 1, owner decisions 2026-12-02 Q1 a / Q2). The database's text default as
// the open captured it from the file's own rows: the database record V3 `text_defaults` and the two NAME-LESS definition rows
// it cites (no name of any kind lives here: names are data in the name catalog). Immutable, built once at open and read O(1)
// by the native resource reader; no lock, no second open of the file. `bound` is false for a database created without text
// defaults ("not yet bound": a V2 record and no definition row): text then stays refused exactly as before.
struct NativeServedTextDefaults {
  bool bound = false;
  core::platform::Uuid charset_uuid, collation_uuid;
  // Charset definition row.
  std::uint64_t min_bytes = 0, max_bytes = 0;
  bool variable_width = false;
  std::uint8_t encoding_class = 0;  // CatalogTextEncodingClass: 1 single_byte, 2 multi_byte, 3 unicode
  core::platform::Uuid charset_default_collation_uuid;
  std::uint64_t charset_resource_epoch = 0, charset_family_epoch = 0;
  // Collation definition row (the ordering identity is the comparison profile).
  core::platform::Uuid collation_parent_charset_uuid;
  std::uint64_t comparison_profile = 0;  // core::resources::CollationProfile
  bool default_for_charset = false, case_insensitive = false, accent_insensitive = false;
  std::uint64_t collation_resource_epoch = 0, collation_family_epoch = 0;
  // The database record's provenance (V3).
  std::uint64_t resource_activation_epoch = 0;
  std::uint8_t source = 0;  // CatalogDatabaseTextDefaultSource
  core::platform::Uuid source_object_uuid;
  std::uint64_t source_generation = 0;
  // SEARCH_KEY: SB_NATIVE_RESOURCE_ARTIFACTS (owner 2026-12-15 Q1). The Unicode tables the open compiled from the database's OWN
  // retained resource artifacts (never the seed-pack path), and those validated artifacts (bytes shared, immutable). Null for a
  // database created without text defaults. The collation lookup hands `unicode_collation` to comparison (UCA profiles).
  std::shared_ptr<const core::resources::UnicodeNormalizationData> unicode_normalization;
  std::shared_ptr<const core::resources::UnicodeCollationData> unicode_collation;
  std::shared_ptr<const std::vector<core::resources::ResourceSeedArtifact>> resource_artifacts;
};

// The serving state of the DATABASE after the open (mirror of the server's NativeServingState; the engine
// does not include server headers).
enum class NativeServedServingState : std::uint8_t { serving = 0, restricted = 1, failed = 2 };

// SEARCH_KEY: SB_NATIVE_SERVING_STATE_CELL (S4e Part 4; found at S4d). The facts below are immutable and built once at
// open, so a LATER failure of the database (the loop's writer failed: the database is `failed` and needs a reopen) cannot
// be written into them. The loop shares this one atomic cell with the facts it publishes and stores the later failure in
// it; the facts' CurrentServingState() answers from the cell. Only the loop writes it (a state can only get worse:
// serving -> failed; restricted and failed are final for the open). Readers load it with acquire; it carries no other data.
struct NativeServedServingStateCell {
  std::atomic<NativeServedServingState> state{NativeServedServingState::serving};
};

// SEARCH_KEY: SB_NATIVE_NAMES_SOURCE (thin-slice S4b rework "Part A", owner 2026-11-20). The one native source of
// NAME ROWS for the existing name registry (LoadNameRegistryState): the committed role-2 name entries of the single
// database file, as plain values. The engine never reads a side file for a native database; this is the read it uses
// instead. Values only: raw name bytes AS STORED (the engine stores names as given), binary identities, the u16 record
// kind, flags and counters; no text identifier of any kind except the stored name itself.
struct NativeNameRowValue {
  core::platform::Uuid name_entry_uuid, object_uuid, scope_uuid, language_uuid, dialect_profile_uuid, identifier_profile_uuid;
  core::platform::Uuid parent_object_uuid, parent_schema_uuid;  // meaningful only when the matching has_ flag is set
  bool has_parent_object = false, has_parent_schema = false;
  std::uint16_t object_kind = 0;      // CatalogRecordKind, the u16 kind (no fixed kind UUID exists yet)
  std::uint8_t name_class = 1;        // CatalogNameClass: 1 primary, 2 alias, 3 compatibility, 4 generated, 5 hidden
  std::uint8_t quote_style = 0;       // CatalogNameQuoteStyle
  bool was_quoted = false, requires_exact_match = false, default_for_language = false, default_for_object = false;
  std::string raw_name_text;          // the one stored copy of the name, bytes as given
  std::uint64_t catalog_generation_id = 0, resource_epoch = 0, name_resolution_epoch = 0;
};
// (Part B S3, 2026-12-01: NativeNameProfileValue, the role-5 identifier profile row reduced for the registry projection's
// fold label, is REMOVED: nothing native folds, so nothing reads a profile's fold mode. The profile ROWS stay in the file until S7.)
// SEARCH_KEY: SB_NAMES_SCOPE_ARGUMENT (2026-11-26). Which name rows a read RETAINS. Every committed name row is still
// visited (the snapshot's digest, entry count and generation maxima are computed over ALL of them, so they change with any
// committed name change whatever the filter), but only the rows the filter selects are copied into `rows`: the rows whose
// scope is in `scopes`, and every row of an object in `objects` (any scope: the scope object's own names, the database
// object's default name). `all_scopes` (the default) retains every row.
struct NativeNamesReadFilter {
  bool all_scopes = true;
  std::vector<core::platform::Uuid> scopes, objects;
};
// The wrapping sum of NativeNameRowDigest over all visited rows is the snapshot's digest (order independent).
inline std::uint64_t NativeNameRowDigest(const NativeNameRowValue& r) noexcept {
  const auto fnv = [](std::uint64_t h, const void* data, std::size_t n) {
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < n; ++i) {
      h ^= p[i];
      h *= 1099511628211ull;
    }
    return h;
  };
  std::uint64_t h = 14695981039346656037ull;
  h = fnv(h, r.name_entry_uuid.bytes.data(), 16);
  h = fnv(h, r.object_uuid.bytes.data(), 16);
  h = fnv(h, r.scope_uuid.bytes.data(), 16);
  h = fnv(h, r.language_uuid.bytes.data(), 16);
  const std::uint64_t length = r.raw_name_text.size();
  h = fnv(h, &length, sizeof length);
  h = fnv(h, r.raw_name_text.data(), r.raw_name_text.size());
  const std::uint8_t flags[] = {static_cast<std::uint8_t>(r.name_class), static_cast<std::uint8_t>(r.default_for_language),
                                static_cast<std::uint8_t>(r.default_for_object), static_cast<std::uint8_t>(r.was_quoted),
                                r.quote_style, static_cast<std::uint8_t>(r.requires_exact_match)};
  h = fnv(h, flags, sizeof flags);
  h = fnv(h, &r.object_kind, sizeof r.object_kind);
  h += 0x9e3779b97f4a7c15ull;  // splitmix64 finaliser: the sum needs well-spread terms
  h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ull;
  h = (h ^ (h >> 27)) * 0x94d049bb133111ebull;
  return h ^ (h >> 31);
}
enum class NativeNamesSnapshotError : std::uint8_t {
  none = 0, invalid_request, database_not_serving, database_failed, wrong_owner, busy, closed, preparation_failure,
  custody_failure, crypto_failure, memory_failure, configuration_source_failure, names_source_failure,
  // SB_NATIVE_CATALOG_STREAM (2026-11-25): the read has no row or byte cap of its own, so a refusal for size is one of the
  // two governed budgets, each with its own code: the registry of versions of rows with history, and the bytes of name rows
  // this snapshot retains for its caller.
  names_history_exhausted, names_retained_budget_exceeded
};
inline const char* NativeNamesSnapshotErrorName(NativeNamesSnapshotError e) noexcept {
  switch (e) {
    case NativeNamesSnapshotError::none: return "none";
    case NativeNamesSnapshotError::invalid_request: return "invalid_request";
    case NativeNamesSnapshotError::database_not_serving: return "database_not_serving";
    case NativeNamesSnapshotError::database_failed: return "database_failed";
    case NativeNamesSnapshotError::wrong_owner: return "wrong_owner";
    case NativeNamesSnapshotError::busy: return "busy";
    case NativeNamesSnapshotError::closed: return "closed";
    case NativeNamesSnapshotError::preparation_failure: return "preparation_failure";
    case NativeNamesSnapshotError::custody_failure: return "custody_failure";
    case NativeNamesSnapshotError::crypto_failure: return "crypto_failure";
    case NativeNamesSnapshotError::memory_failure: return "memory_failure";
    case NativeNamesSnapshotError::configuration_source_failure: return "configuration_source_failure";
    case NativeNamesSnapshotError::names_source_failure: return "names_source_failure";
    case NativeNamesSnapshotError::names_history_exhausted: return "names_history_exhausted";
    case NativeNamesSnapshotError::names_retained_budget_exceeded: return "names_retained_budget_exceeded";
  }
  return "";
}
// One specific code per cause (owner Q193); the codes are INTERNAL, the wire layer decides what a client sees.
inline const char* NativeNamesSnapshotErrorCode(NativeNamesSnapshotError e) noexcept {
  switch (e) {
    case NativeNamesSnapshotError::none: return "";
    case NativeNamesSnapshotError::invalid_request: return "CATALOG.NAMES_SNAPSHOT_NATIVE_REQUEST_INVALID";
    case NativeNamesSnapshotError::database_not_serving: return "CATALOG.NAMES_SNAPSHOT_NATIVE_DATABASE_NOT_SERVING";
    case NativeNamesSnapshotError::database_failed: return "CATALOG.NAMES_SNAPSHOT_NATIVE_DATABASE_FAILED";
    case NativeNamesSnapshotError::wrong_owner: return "CATALOG.NAMES_SNAPSHOT_NATIVE_READ_WRONG_OWNER";
    case NativeNamesSnapshotError::busy: return "CATALOG.NAMES_SNAPSHOT_NATIVE_READ_BUSY";
    case NativeNamesSnapshotError::closed: return "CATALOG.NAMES_SNAPSHOT_NATIVE_READ_CLOSED";
    case NativeNamesSnapshotError::preparation_failure: return "CATALOG.NAMES_SNAPSHOT_NATIVE_READ_PREPARATION_FAILED";
    case NativeNamesSnapshotError::custody_failure: return "CATALOG.NAMES_SNAPSHOT_NATIVE_READ_CUSTODY_FAILED";
    case NativeNamesSnapshotError::crypto_failure: return "CATALOG.NAMES_SNAPSHOT_NATIVE_READ_CRYPTO_SCOPE_FAILED";
    case NativeNamesSnapshotError::memory_failure: return "CATALOG.NAMES_SNAPSHOT_NATIVE_READ_MEMORY_FAILED";
    case NativeNamesSnapshotError::configuration_source_failure: return "CATALOG.NAMES_SNAPSHOT_NATIVE_CONFIGURATION_SOURCE_FAILED";
    case NativeNamesSnapshotError::names_source_failure: return "CATALOG.NAMES_SNAPSHOT_NATIVE_NAMES_SOURCE_FAILED";
    case NativeNamesSnapshotError::names_history_exhausted: return "CATALOG.NAMES_SNAPSHOT_NATIVE_HISTORY_BUDGET_EXCEEDED";
    case NativeNamesSnapshotError::names_retained_budget_exceeded: return "CATALOG.NAMES_SNAPSHOT_NATIVE_RETAINED_BUDGET_EXCEEDED";
  }
  return "";
}
struct NativeNamesSnapshot {
  NativeNamesSnapshotError error = NativeNamesSnapshotError::invalid_request;
  // Structured detail of an infrastructure refusal (enum numbers, never text).
  std::uint32_t source_error = 0, relation_error = 0, custody_error = 0;
  core::platform::Uuid database_uuid;
  std::vector<NativeNameRowValue> rows;          // live, active, committed name entries (role 2) the read's filter retained
  // SB_NAMES_SCOPE_ARGUMENT: over ALL live committed name entries, whatever the filter retained.
  std::uint64_t names_digest = 0, visible_entry_count = 0, max_catalog_generation_id = 0, max_name_resolution_epoch = 0;
  // The database's authorization policy bodies' user schema (the principals' name scope); the login (S4c) reads it
  // here instead of a separate resolver. Distinct values, normally exactly one.
  std::vector<core::platform::Uuid> principal_schemas;
  bool ok() const noexcept { return error == NativeNamesSnapshotError::none; }
};
// SEARCH_KEY: SB_NAME_SNAPSHOT_OWN_TXN (owner rule 2026-11-20): everything that reads or writes the database runs
// inside a full MGA transaction, so a session's own uncommitted names are visible to it. SEAM: until S4e's session /
// transaction exists this source reads the COMMITTED snapshot, with no transaction, exactly as S4a/S4b did; the
// transaction parameter of this call arrives with S4e. Do not invent a transaction here.
//
// Implemented by the server's database loop. Read() may be called from any thread: from the loop thread it reads
// directly (S4c's login runs as loop work); from any other thread it is a request on the loop's queue and waits.
class NativeNamesSource {
 public:
  virtual ~NativeNamesSource() = default;
  // The all-scopes read (every live committed name row retained): the registry projection and UuidToName, whose answers
  // are not confined to one scope, use it.
  NativeNamesSnapshot Read() const noexcept { return Read(NativeNamesReadFilter{}); }
  // SB_NAMES_SCOPE_ARGUMENT: retain only the rows the filter selects (see NativeNamesReadFilter).
  virtual NativeNamesSnapshot Read(const NativeNamesReadFilter& filter) const noexcept = 0;
};

// SB_NATIVE_LOGIN_SOURCE (S4c): defined in native_login_material.hpp (which includes this header).
class NativeLoginSource;

// SEARCH_KEY: SB_NATIVE_STATEMENT_RECEIPT_SOURCE (thin-slice S4f; owner Q298: "the receipt forks: cohort from the facts,
// inventory from the native TIP reader, are built with S4's session and transaction"). The ONE way the engine's statement
// receipt learns what only the database loop knows: whether the session is open and approved, whether the transaction is
// active and owned by that session, what the transaction saw when it BEGAN, the live inventory, and the catalog
// generation as that snapshot sees it. Read only (no write, no sync); from any thread it is a request on the loop's queue
// and waits (the loop's ownership table and the thread-affine TIP reader are the loop's), exactly like the names source.
// Values only: binary identities, counters, enums; no text.
enum class NativeReceiptSourceError : std::uint8_t {
  none = 0,
  invalid_request,       // a nil session or transaction identity
  closed,                // the loop is gone / closing / the source outlived its loop
  database_not_serving,  // not serving (opening, closing)
  database_failed,       // the live state is `failed`: needs a reopen
  database_restricted,   // `restricted` (Q299): login is allowed, no transaction is
  busy,                  // the loop's queue is full
  session_not_open,      // the loop holds no open (approved, not ended) session by that UUID
  transaction_not_active,// no active transaction of that UUID in the loop's ownership table (ended, never begun, unknown)
  not_owner,             // the transaction is owned by another session
  identity_mismatch,     // the table's record disagrees with the durable header's session / principal citation
  snapshot_unavailable,  // the begin-time snapshot was not captured (a transaction that did not begin through the loop)
  inventory_unavailable, // the live TIP could not be read or built
  names_unavailable,     // the catalog generation at the snapshot could not be read
  isolation_unsupported, // a native receipt knows only snapshot_stable and read_committed_statement
  // SB_SIMULATED_READER_PERMANENT_NO_WRITE (SU-1 round 5): a memory_simulated reader is valid only in a PERMANENT no-write state (restricted,
  // or the startup gate pass sealed with the primary not read_write); anything else refuses with this code.
  simulated_reader_not_permanent
};
inline const char* NativeReceiptSourceErrorName(NativeReceiptSourceError e) noexcept {
  switch (e) {
    case NativeReceiptSourceError::none: return "none";
    case NativeReceiptSourceError::invalid_request: return "invalid_request";
    case NativeReceiptSourceError::closed: return "closed";
    case NativeReceiptSourceError::database_not_serving: return "database_not_serving";
    case NativeReceiptSourceError::database_failed: return "database_failed";
    case NativeReceiptSourceError::database_restricted: return "database_restricted";
    case NativeReceiptSourceError::busy: return "busy";
    case NativeReceiptSourceError::session_not_open: return "session_not_open";
    case NativeReceiptSourceError::transaction_not_active: return "transaction_not_active";
    case NativeReceiptSourceError::not_owner: return "not_owner";
    case NativeReceiptSourceError::identity_mismatch: return "identity_mismatch";
    case NativeReceiptSourceError::snapshot_unavailable: return "snapshot_unavailable";
    case NativeReceiptSourceError::inventory_unavailable: return "inventory_unavailable";
    case NativeReceiptSourceError::names_unavailable: return "names_unavailable";
    case NativeReceiptSourceError::isolation_unsupported: return "isolation_unsupported";
    case NativeReceiptSourceError::simulated_reader_not_permanent: return "simulated_reader_not_permanent";
  }
  return "";
}
struct NativeReceiptInput {
  NativeReceiptSourceError error = NativeReceiptSourceError::invalid_request;
  // The session record the loop holds (the durable ledger record that opened it).
  core::platform::Uuid session_uuid, principal_uuid, attachment_uuid, engine_instance_uuid;
  std::uint64_t session_policy_generation = 0, session_security_generation = 0;
  // The transaction (its durable header's citation): order, UUID, isolation profile byte (IsolationProfileKind), intent.
  std::uint64_t transaction_order = 0;
  core::platform::Uuid transaction_uuid;
  std::uint8_t isolation_profile = 0;
  bool read_only = false;
  // SB_SIMULATED_READ_ONLY_TXN (SU-1 item 5): the loop's answer that this is a memory_simulated transaction (order 0, nothing written). The
  // engine admits a context with local transaction id 0 ONLY when this is set.
  bool memory_simulated = false;
  // The live inventory as the loop read it from the TIP for this lookup (the receipt's inventory snapshot): its Next and
  // one entry per used slot with a header (the existing in-memory shape the transaction layer works with).
  std::shared_ptr<const transaction::mga::LocalTransactionInventory> inventory;
  // What the transaction saw when it BEGAN (snapshot_stable): the visibility value captured in memory before the begin
  // (the TIP does not record it), with the reader set to this transaction. For read_committed_statement the loop builds
  // the value from the inventory it just read (a statement's snapshot is taken at the statement).
  bool snapshot_is_begin_capture = false;
  std::shared_ptr<const transaction::mga::VisibilitySnapshot> snapshot;
  // SB_NATIVE_CATALOG_ROOT_COUNTERS (S4g part 1). The epochs the receipt carries, from the catalog ROOT (one page read, O(1)):
  // the root as it stands now (latest committed advance), NOT as this transaction's snapshot sees the committed names. (OLD, S4f: the
  // maxima over the name rows visible to the snapshot, one scan of the names relation per acquire, with a digest and a count; the
  // security and resource epochs had no native source and were whatever the caller supplied.) See NativeCatalogEpochs.
  std::uint64_t catalog_generation_id = 0, name_resolution_epoch = 0, security_epoch = 0, resource_epoch = 0, schema_epoch = 0;
  bool ok() const noexcept { return error == NativeReceiptSourceError::none; }
};
// SEARCH_KEY: SB_NATIVE_CATALOG_ROOT_COUNTERS (S4g part 1). What the catalog root says now, mapped to the values a statement context
// carries. The root holds catalog_generation, schema_epoch, security_epoch and resource_epoch and NOTHING ELSE of the kind:
//  * catalog_generation_id = root.catalog_generation (advances on every catalog commit that advances the root);
//  * security_epoch = root.security_epoch;
//  * resource_epoch = root.resource_epoch + 1: the root's own value is ZERO at create ("no resource activation yet", the spec), a
//    statement context requires a non-zero resource epoch, so the context's epoch is the activation count plus one (1 = none yet);
//    it changes exactly when the root's does (OWNER QUESTION, one place to change: NativeContextResourceEpoch);
//  * name_resolution_epoch = root.catalog_generation: the root carries no separate name-registry epoch, and the generation changes
//    on EVERY catalog commit, so it can only over-invalidate (never miss a name change) (OWNER QUESTION, one place to change).
// These are "latest committed", not per snapshot: the root keeps no history. A snapshot_stable transaction that began before a catalog
// commit and acquires a receipt after it carries the NEWER values: the receipt's generation is an invalidation counter (a change
// signal), not a view stamp; which names the transaction sees is still decided by its snapshot when the names are read.
// SEARCH_KEY: SB_NATIVE_TXN_BEGIN_GENERATION (S4g part 1). The "TxnBegin executor availability generation" a TXBH handle carries
// (non-zero by the handle's encoding). A native transaction is begun by the database loop itself (S4d), not by an SBLR TXN_BEGIN
// executor, so no availability-table row stands behind it and the table's TxnBegin row stays NOT allow-listed (this step enables
// only NAME_RESOLVE). The generation a native handle carries is this constant: the begin of a loop-begun transaction, which equals
// the generation an installed row of the native availability table reports (1), so the value does not change when the TxnBegin row is
// allow-listed later. OWNER QUESTION: confirm, or name another source.
inline constexpr std::uint64_t kNativeLoopBeginGeneration = 1;
inline std::uint64_t NativeContextResourceEpoch(std::uint64_t root_resource_epoch) noexcept { return root_resource_epoch + 1; }
struct NativeCatalogEpochs {
  NativeReceiptSourceError error = NativeReceiptSourceError::invalid_request;  // names_unavailable: the root could not be read
  std::uint64_t catalog_generation_id = 0, name_resolution_epoch = 0, security_epoch = 0, resource_epoch = 0, schema_epoch = 0;
  std::uint32_t root_pages_read = 0;  // 1 on success; the test's O(1) evidence
  bool ok() const noexcept { return error == NativeReceiptSourceError::none; }
};
class NativeReceiptSource {
 public:
  virtual ~NativeReceiptSource() = default;
  // The catalog root's counters mapped as above, from any thread (queued onto the loop thread when needed). No session, no
  // transaction, no write.
  virtual NativeCatalogEpochs ReadCatalogEpochs() const noexcept = 0;
  virtual NativeReceiptInput Lookup(const core::platform::Uuid& session_uuid,
                                    const core::platform::Uuid& transaction_uuid) const noexcept = 0;
};

struct NativeServedDatabaseFacts {
  // Identity, from page zero as the loop verified it.
  core::platform::Uuid database_uuid;
  core::platform::Uuid filespace_uuid;
  core::platform::Uuid page_profile_uuid;    // the primary page-size profile
  core::platform::Uuid engine_instance_uuid; // this open's engine instance
  std::uint32_t page_size_bytes = 0;
  std::uint64_t total_pages = 0;
  // Page zero's fixed roots, as verified (kind + page reference per root). The first block and page zero are
  // the only things the open needs; everything else is found through these.
  std::vector<storage::disk::FilespaceRootReference> fixed_roots;
  // The datatype cohort of the database record the open captured (catalog_snapshot_uuid + two generations).
  // Absent means the database record carried none: the statement path refuses (an explicit migration is needed,
  // never a relabel), exactly as the legacy catalog identity read did.
  bool datatype_cohort_present = false;
  // SB_NATIVE_TEXT_DEFAULTS: the text default the open captured (bound=false: not yet bound).
  NativeServedTextDefaults text_defaults;
  core::platform::Uuid datatype_catalog_snapshot_uuid;
  std::uint64_t datatype_catalog_generation = 0;
  std::uint64_t datatype_registry_generation = 0;
  // SEARCH_KEY: SB_NATIVE_TXN_BEGIN_AUTHORITY (S4g part 1, owner agreed 2026-12-05). The transaction-begin authority a native receipt
  // carries, copied by the loop from the NativeTransactionPolicyDeclarations the open ALREADY resolved from real selected rows
  // (ResolveStartupTransactionPolicies): the database's DEFAULT isolation profile (its profile uuid and generation) and its
  // transaction policy (the policy descriptor's policy uuid and generation: the pair that pins "the policy snapshot" the begin
  // authority names; OWNER QUESTION: the descriptor's policy_version_uuid is the alternative identity). Absent when the declarations
  // did not resolve (a database whose transaction policy rows are missing never serves, so this is false only for a marker built
  // without a loop). Read mode, authority scope, wait policy and deadline keep the begin authority's defaults (read_write, local,
  // fail, none); mapping the wait policy from the declarations' lock policies is a later owner item.
  bool transaction_begin_authority_present = false;
  // The kind (IsolationProfileKind) of that default profile: a TXBH handle names the profile the transaction really runs under, so a native
  // receipt publishes the begin authority and the TXBH only for a transaction whose isolation byte is this kind (the header's own).
  std::uint8_t begin_isolation_profile_kind = 0;
  // Every isolation profile the declarations resolved (the DEFAULT profile and the STARTUP profile, one entry when they are the same row): a
  // receipt picks the one whose kind is the transaction's own isolation byte, so the TXBH names the profile the transaction runs under
  // (the database's default is read_committed_statement; the loop begins a user's first transaction under snapshot_stable, the startup
  // profile's kind). A kind with no entry has no native source: no begin authority, no TXBH.
  struct IsolationProfile {
    std::uint8_t kind = 0;
    core::platform::Uuid profile_uuid;
    std::uint64_t generation = 0;
  };
  std::vector<IsolationProfile> begin_isolation_profiles;
  core::platform::Uuid begin_isolation_profile_uuid, begin_policy_snapshot_uuid;
  std::uint64_t begin_isolation_profile_generation = 0, begin_policy_generation = 0;
  // SB_NATIVE_POLICY_SNAPSHOT (owner 2026-11-29 decision 2): begin_policy_snapshot_uuid / begin_policy_generation are the
  // policy SNAPSHOT and its (pack) generation when begin_policy_snapshot_bound; the transaction-policy DESCRIPTOR the begin
  // authority was built from is carried here under its own names. A database not yet bound has no snapshot: both pairs hold
  // the descriptor's identity and generation. Process-local, never serialized.
  bool begin_policy_snapshot_bound = false;
  core::platform::Uuid begin_policy_descriptor_uuid;
  std::uint64_t begin_policy_descriptor_generation = 0;
  // Transaction-inventory facts at open (after Restart): next transaction order and the six stored horizons.
  std::uint64_t tip_next_transaction = 0;
  std::uint64_t tip_horizon_oit = 0, tip_horizon_oat = 0, tip_horizon_ost = 0, tip_horizon_oct = 0,
                tip_horizon_oar = 0, tip_horizon_olr = 0;
  // The identity of the per-build native executor availability table in force (SBLR availability registry
  // entry points answer from this table, never from a side file). A build constant.
  core::platform::Uuid availability_table_uuid;
  NativeServedServingState serving_state = NativeServedServingState::serving;  // AS AT OPEN; readers use CurrentServingState()
  // S4e Part 4: the live cell (see NativeServedServingStateCell); null only in a marker built without a loop.
  std::shared_ptr<NativeServedServingStateCell> serving_state_cell;
  // The serving state NOW: the open's state, or `failed` when the loop later failed (never better than the open's).
  NativeServedServingState CurrentServingState() const noexcept {
    if (!serving_state_cell) return serving_state;
    const auto live = serving_state_cell->state.load(std::memory_order_acquire);
    return serving_state == NativeServedServingState::serving ? live : serving_state;
  }
  // The machine token behind the state NOW: the open's, or the writer-failure token when the loop failed later.
  std::string CurrentServingDiagnosticCode() const {
    if (serving_state == NativeServedServingState::serving && CurrentServingState() == NativeServedServingState::failed)
      return "DATABASE.TRANSACTION_WRITE_FAILED";
    return serving_diagnostic_code;
  }
  // The code of the loop's diagnostic behind a restricted / failed state (e.g. DATABASE.RESTART_WRITE_FAILED,
  // DATABASE.OPEN_RESTRICTED_UNRESOLVED_TRANSACTIONS); empty when serving. A machine token, not prose.
  std::string serving_diagnostic_code;
  // SB_NATIVE_NAMES_SOURCE: the committed name rows of this database's single file (see NativeNamesSource). Set by
  // the loop with the marker; null only in a marker built without a loop.
  std::shared_ptr<const NativeNamesSource> names_source;
  // SB_NATIVE_LOGIN_SOURCE (S4c): the one way a native login reaches the loop (snapshot-point scope, names then
  // credential read). Set by the loop with the marker; null only in a marker built without a loop.
  std::shared_ptr<const NativeLoginSource> login_source;
  // SB_NATIVE_STATEMENT_RECEIPT_SOURCE (S4f): the one way the statement receipt reaches the loop's session, transaction
  // and snapshot knowledge. Set by the loop with the marker; null only in a marker built without a loop (the receipt then
  // refuses ENGINE.STATEMENT_CONTEXT.NATIVE_RECEIPT_SOURCE_UNAVAILABLE).
  std::shared_ptr<const NativeReceiptSource> receipt_source;
};

}  // namespace scratchbird::engine::internal_api
