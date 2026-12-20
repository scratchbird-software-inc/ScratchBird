// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
//
// SEARCH_KEY: SB_CATALOG_NAME_INSERT
// In-place writes W3b-1b-1: a transaction inserts a named object (definition,
// name vector, default name entry) in place, on databases written by the
// production create, one page size per run (--profile N). The databases,
// transactions, oracle and committed reads are those of
// native_catalog_insert_writer_test (and through it
// native_catalog_version_writer_test), included below.
//
// The named object is a generic policy row (a mechanics fixture) with its
// names built as the create builds them (BuildBootstrapNamedCreationUnit):
// both name rows copy the definition's metadata, the entry's keys are derived
// by DeriveCatalogIdentifierLookupKeysInto under the database's identifier
// profile, and the vector names the database's naming collision policy, all
// taken from a committed policy object's names (the template).
//
// Startup verification is run on a committed capture (the production cohort
// reader): name, naming-profile, collision and security-reference
// verification accept the committed named object, and full catalog
// verification refuses at exactly the audit verifier's event_binding (its
// rows cite the create's event, whose origin is transaction 1: the
// catalog-change audit event comes with W3b-2, and this is its flip target).
// [W3b-2b: flipped. Every transaction writes its catalog.metadata_change event
// at BEGIN and every definition cites it: full verification passes.]
//   - A named object by a transaction in progress (not visible), committed
//     (visible; verifiers as above).
//   - Collisions: the template's own name, and the same name in another case
//     when the identifier profile folds it, refuse duplicate_name; a name
//     another transaction in progress inserted is write_conflict naming it,
//     insertable once it rolls back, a duplicate once it commits; two entries
//     of one request with one key; an alias of the same object is admitted.
//   - Refusals before any write: keys, profiles, supplements, policy, vector,
//     relation rules, name/payload presence, binding, database kind.
//   - One class in one scope under a second collision policy the transaction
//     inserted: invalid_name (startup's conflicting_policy).
//   - Name rows at keys between two keys and below the smallest of the names
//     relation (index_full where its leftmost leaf is full).
// Where the names relation has no room at a page size (no reached leaf, or a
// full rightmost index leaf), the named insert refuses relation_full or
// index_full with no write and the scenarios that need a committed named
// object report that; refusals that precede placement are still run.
#define SB_CATALOG_INSERT_WRITER_TEST_WITHOUT_MAIN
#include "native_catalog_insert_writer_test.cpp"

#include "catalog_construction_intent.hpp"
#include "catalog_identifier_lookup_key.hpp"
#include "catalog_metadata_change.hpp"
#include <functional>
#include "catalog_identifier_profile.hpp"
#include "catalog_naming_collision_policy.hpp"
#include "catalog_policy_descriptor.hpp"
#include "catalog_records.hpp"
#include <memory>
#include <sstream>
#include "native_catalog_cohort_capture.hpp"
#include "native_catalog_cohort_lease_reader.hpp"
#include "engine/internal_api/catalog/native_catalog_metadata_verification.hpp"
#include "engine/internal_api/verification/native_startup_catalog_allocation.hpp"

namespace {
namespace ia = scratchbird::engine::internal_api;

// ---- The template: a committed policy object's names -----------------------------------
struct NameTemplate {
  c::CatalogNameVector vector;
  c::CatalogNameEntry entry;
  // The decoded profile borrows its text from the payload it came from: the
  // payload is held here, on the heap, for the template's life.
  std::shared_ptr<const std::string> identifier_payload;
  c::CatalogIdentifierResolutionProfile identifier;
  Uuid object;
};
// Every name in the names relation, its envelope decoded against where it is.
struct StoredNames {
  std::vector<c::CatalogNameVector> vectors;
  std::vector<c::CatalogNameEntry> entries;
};
StoredNames NamesOf(const Db& b, std::span<const byte> file) {
  RoleScope scope(b, 2);
  const auto rel = ReadRelation(b, file);
  StoredNames out;
  for (const auto& l : rel.leaves)
    for (const auto& row : l.leaf.body.rows) {
      const auto& m = l.metadata.at(row.version_uuid);
      const c::CatalogNameVersionBinding at{
          {UuidKind::database, l.leaf.header.database_uuid}, {UuidKind::filespace, l.leaf.header.filespace_uuid},
          row.row_uuid, {UuidKind::row, row.version_uuid}, m.record.header.object_uuid, row.transaction_uuid, l.page,
          row.stable_slot_id, row.storage_generation, row.row_version, row.local_transaction_id, m.catalog_generation};
      const std::vector<byte> bytes(reinterpret_cast<const byte*>(m.record.payload.data()),
                                    reinterpret_cast<const byte*>(m.record.payload.data()) + m.record.payload.size());
      const auto decoded = c::DecodeCatalogNameEnvelope(bytes, at);
      Check(decoded.ok(), "every stored name decodes against where it is");
      if (const auto* v = std::get_if<c::CatalogNameVector>(&decoded.record->payload)) out.vectors.push_back(*v);
      if (const auto* e = std::get_if<c::CatalogNameEntry>(&decoded.record->payload)) out.entries.push_back(*e);
    }
  return out;
}
NameTemplate Template(const Db& b, std::span<const byte> file) {
  const auto names = NamesOf(b, file);
  for (const auto& e : names.entries) {
    if (e.object_kind != c::CatalogRecordKind::policy || !e.default_for_object || e.lifecycle_state != c::CatalogNameLifecycle::active) continue;
    const auto v = std::find_if(names.vectors.begin(), names.vectors.end(),
                                [&](const auto& x) { return x.name_vector_uuid.value == e.name_vector_uuid.value; });
    if (v == names.vectors.end()) continue;
    RoleScope scope(b, 5);
    const auto profiles = ReadRelation(b, file);
    for (const auto& l : profiles.leaves)
      for (const auto& [version, m] : l.metadata)
        if (m.record.header.object_uuid.value == e.identifier_profile_uuid.value) {
          auto payload = std::make_shared<const std::string>(m.record.payload);
          const auto profile = c::DecodeCatalogIdentifierProfile(*payload);
          Check(profile.ok(), "the template's identifier profile decodes");
          return {*v, e, payload, *profile.record, e.object_uuid.value};
        }
  }
  throw std::runtime_error("no named policy object to take names from");
}

// ---- A named object --------------------------------------------------------------------
struct Named {
  db::CatalogInsertRow definition, vector, entry;
  std::vector<db::CatalogInsertRow> Rows() const { return {definition, vector, entry}; }
  // The entry first: its checks run before anything is placed (the writer
  // finds its vector anywhere in the request), so a refusal does not depend
  // on room.
  std::vector<db::CatalogInsertRow> EntryFirst() const { return {entry, vector, definition}; }
};
c::CatalogNameEntry Keyed(c::CatalogNameEntry e, const NameTemplate& t, const std::string& text) {
  e.raw_name_text = text;
  e.was_quoted = false;
  e.quote_style = c::CatalogNameQuoteStyle::none;
  e.requires_exact_match = false;
  // SB_NATIVE_NAME_ROW_V4 (owner Q147 = 1): the row stores the raw text and
  // the lane inputs; its keys are derived at read. The text must still be one
  // the profile admits. (Was: both lanes and the display stored here.)
  const c::CatalogIdentifierKeyRequest request{&t.identifier, text, false, c::CatalogNameQuoteStyle::none, false};
  std::vector<byte> backing(2 * text.size() + 2);
  const auto derived = c::DeriveCatalogIdentifierLookupKeysInto(request, backing);
  if (!derived.ok()) std::cerr << "key derivation error=" << int(derived.error) << " text=" << text << '\n';
  Check(derived.ok(), "the name's keys derive");
  return e;
}
// (OwnLaneText, AsLane: SB_NATIVE_NAME_ROW_V4 oracles, from native_catalog_insert_writer_test.cpp, included above.)
// SB_NATIVE_NAME_PATH since SB_NATIVE_NAME_ROW_V4 (owner Q157 = 1): an
// entry's path is walked at read from its scope; nothing of it is stored.
// (Was: PathBeside, which wrote the full path of an entry named beside a
// neighbour - the neighbour's stored path without its own component, then the
// entry's own key - before every insert or rename, with Escaped and OwnKey.)
// The definition in `role` at row `key`; its vector and entry in the names
// relation at `vector_key` and `entry_key`. Its parent and schema are the
// template object's, so its name resolves in the template's scope.
Named NamedObject(const Db& b, std::span<const byte> file, const NameTemplate& t, u16 role, const Uuid& key,
                  const Uuid& vector_key, const Uuid& entry_key, unsigned k, u64 n, const std::string& text) {
  Named out;
  out.definition = Row(b, file, role, key, k, n);
  auto& d = out.definition.metadata;
  d.record.header.parent_uuid = {UuidKind::object, t.entry.scope_uuid.value};
  d.owning_schema_uuid = t.entry.parent_schema_uuid ? scratchbird::core::platform::TypedUuid{UuidKind::schema, t.entry.parent_schema_uuid->value}
                                                    : scratchbird::core::platform::TypedUuid{};
  const auto object = d.record.header.object_uuid;
  const scratchbird::core::platform::TypedUuid vector{UuidKind::object, V7(Ms(key), 0x710000 + k)};
  const scratchbird::core::platform::TypedUuid entry{UuidKind::object, V7(Ms(key), 0x720000 + k)};
  /* SB_CATALOG_NO_NAME_REFERENCE (Q248 = 1; Q261(b) = 1, 2026-11-18): no default_name_uuid, no name_vector_uuid */
  d.retired_transaction_uuid = {};  // live: no retiring transaction

  auto vm = d;
  vm.record.header.kind = c::CatalogRecordKind::localized_name;
  vm.record.header.object_uuid = vector;
  vm.record.header.row_uuid = {UuidKind::row, vector_key};
  vm.record.header.parent_uuid = object;
  vm.record.payload.clear();
  vm.object_subtype = scratchbird::core::catalog::CatalogObjectSubtype::name_vector;
  auto em = d;
  em.record.header.kind = c::CatalogRecordKind::localized_name;
  em.record.header.object_uuid = entry;
  em.record.header.row_uuid = {UuidKind::row, entry_key};
  em.record.header.parent_uuid = vector;
  em.record.payload.clear();
  em.object_subtype = scratchbird::core::catalog::CatalogObjectSubtype::name_entry;
  em.resource_epoch = t.entry.resource_epoch;  // the name key's epoch, as the create sets it

  auto v = t.vector;
  v.name_vector_uuid = vector;
  v.object_uuid = object;
  if (d.owning_schema_uuid.value.is_nil()) v.owning_schema_uuid.reset();
  else v.owning_schema_uuid = d.owning_schema_uuid;
  /* SB_NATIVE_NAME_DEFAULTS_ON_ENTRIES (owner Q228 revisited): no vector default */
  v.catalog_generation_id = vm.catalog_generation;
  v.security_policy_uuid = d.security_policy_uuid;
  v.lifecycle_state = c::CatalogNameLifecycle::active;

  auto e = Keyed(t.entry, t, text);
  e.name_entry_uuid = entry;
  e.name_vector_uuid = vector;
  e.object_uuid = object;
  e.scope_uuid = d.record.header.parent_uuid;
  if (d.owning_schema_uuid.value.is_nil()) e.parent_schema_uuid.reset();
  else e.parent_schema_uuid = d.owning_schema_uuid;
  e.parent_object_uuid.reset();
  e.language_uuid = t.entry.language_uuid;  // (was v.default_language_uuid: SB_NATIVE_NAME_DEFAULTS_ON_ENTRIES)
  e.name_class = c::CatalogNameClass::primary;
  e.catalog_generation_id = em.catalog_generation;
  e.created_transaction_uuid = d.creator_transaction_uuid;
  e.security_policy_uuid = d.security_policy_uuid;
  e.resource_epoch = em.resource_epoch;
  e.default_for_language = true;
  e.default_for_object = true;
  e.lifecycle_state = c::CatalogNameLifecycle::active;
  e.dropped_transaction_uuid.reset();

  out.vector = {2, vector_key, VersionId(k + 3000), vm, c::CatalogNamePayload{v}};
  out.entry = {2, entry_key, VersionId(k + 6000), em, c::CatalogNamePayload{e}};
  Check(c::CatalogNamePayloadMatchesMetadata(*out.vector.name, vm) &&
            c::CatalogNamePayloadMatchesMetadata(*out.entry.name, em),
        "the named object's names agree with their metadata");
  return out;
}
// Another entry (an alias, not the default) for the object `of` names.
db::CatalogInsertRow Alias(const Named& of, const NameTemplate& t, const Uuid& key, unsigned k, u64 n,
                           const std::string& text) {
  auto row = of.entry;
  row.row_uuid = key;
  row.version_uuid = VersionId(k + 6000);
  const scratchbird::core::platform::TypedUuid id{UuidKind::object, V7(Ms(key), 0x730000 + k)};
  row.metadata.record.header.object_uuid = id;
  row.metadata.record.header.row_uuid = {UuidKind::row, key};
  /* SB_CATALOG_NO_NAME_REFERENCE (owner Q248 = 1): no default_name_uuid */
  row.metadata.creator_transaction_uuid = {UuidKind::transaction, TxId(n)};
  row.metadata.creator_local_transaction_id = n;
  auto e = Keyed(std::get<c::CatalogNameEntry>(*of.entry.name), t, text);
  e.name_entry_uuid = id;
  e.name_class = c::CatalogNameClass::alias;
  e.default_for_object = false;
  e.default_for_language = false;
  e.created_transaction_uuid = row.metadata.creator_transaction_uuid;
  row.name = c::CatalogNamePayload{e};
  Check(c::CatalogNamePayloadMatchesMetadata(*row.name, row.metadata), "the alias agrees with its metadata");
  return row;
}

// SEARCH_KEY: SB_NATIVE_NAME_DEFINITION_LOCK (owner Q247 = yes, 2026-11-16:
// every name drop, default switch and add also updates the object's
// definition row, a successor that changes nothing else). The successor of
// `object`'s definition row by `n` (version VersionId(k)), citing n's event,
// with page identities should its relation need a leaf. (Was: name writes
// took no definition version.)
// The base: n's own newest version, else the committed one (a committed
// read of the file: rolled-back versions passed over).
db::CatalogVersionRequest TouchRequest(const Db& b, const std::string& path, const Uuid& object, u64 n, unsigned k) {
  const auto file = ReadAll(path);
  std::optional<db::CatalogVersionRequest> r;
  for (const u16 at : {u16{1}, u16{3}, u16{4}, u16{5}, u16{6}}) {
    if (r) break;
    RoleScope scope(b, at);
    const auto rel = ReadRelation(b, file);
    for (const auto& l : rel.leaves)
      for (const auto& row : l.leaf.body.rows)
        if (!r && l.metadata.at(row.version_uuid).record.header.object_uuid.value == object) {
          std::optional<Uuid> base;
          for (const auto& v : rel.Versions(row.row_uuid.value))
            if (!base && rel.At(v.first).leaf.body.rows[v.second].local_transaction_id == n)
              base = rel.At(v.first).leaf.body.rows[v.second].version_uuid;
          if (!base) {
            const auto seen = Peek(b, path, row.row_uuid.value);
            Check(seen.read && seen.version.has_value() && !seen.deleted, "the definition's committed version");
            base = seen.version;
          }
          r = Successor(b, rel, row.row_uuid.value, *base, n, VersionId(k));
        }
  }
  Check(r.has_value(), "the object's definition is found");
  for (unsigned i = 0; i < 8; ++i)
    r->new_pages.push_back({V7(kT + 3700000 + 20 * u64{k} + i, 0x5e0000 + k), V7(kT + 3700000 + 20 * u64{k} + i, 0x5f0000 + k)});
  return *r;
}
db::CatalogVersionWriteResult TouchDefinition(const Db& b, d::CarefulWriteSink& sink, const std::string& path, const Uuid& object,
                                              u64 n, unsigned k) {
  return db::WriteCatalogSuccessorVersion(sink, GrowingBinding(b), TouchRequest(b, path, object, n, k));
}
void Touch(const Db& b, d::CarefulWriteSink& sink, const std::string& path, const Uuid& object, u64 n, unsigned k,
           const std::string& label) {
  const auto result = TouchDefinition(b, sink, path, object, n, k);
  if (!result.ok()) std::cerr << label << ": touch: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
  Check(result.ok(), label + ": the object's definition row written (Q247)");
}

// ---- Startup verification on a committed capture -----------------------------------------
struct Verified {
  ia::NativeCatalogMetadataVerification full;
  ia::NativeCatalogNameTreeVerification name_trees;  // SB_NATIVE_NAME_TREES, run on its own
  ia::NativeCatalogNameVerification names;
  ia::NativeCatalogSecurityReferenceVerification security;
  ia::NativeCatalogNamingProfileVerification profiles;
  ia::NativeCatalogCollisionVerification collisions;
  // The startup allocation check over the capture's physical pages: every
  // page the allocation map holds that the capture reaches matches it, and
  // every captured page is matched (SB_CATALOG_NEW_PAGES: system pages too).
  bool allocation = false;
  // Set when the caller admits a refused capture and it was refused.
  std::optional<db::NativeCatalogCohortInspection> refused;
};
// On a copy of the file as it stands (a writing session keeps its device open).
// `tier`: 1 is the startup complete-scan tier; a larger value is a TEST-ONLY
// tier (that many times its bytes and rows), so the verifiers can be run over a
// names relation grown past the startup tier. The startup tier's refusal of
// such a relation is asserted separately (ExpectNamedVerification).
Verified Verify(const Db& b, const std::string& original, bool admit_refusal = false, usize tier = 1) {
  const auto path = b.Copy(ReadAll(original), "verify.db");
  d::FileDevice device;
  Check(device.Open(path, d::FileOpenMode::open_existing_read_only).ok(), "independent read-only open");
  Verified out;
  {
    const std::vector<d::NativeFilespaceDevice> files{{b.primary, b.profile, &device}};
    Grant g(b.database, 512u << 20);  // the page-buffer pool limit of the default memory policy
    auto fixed = db::AcquireNativeFixedRootMemoryLease(b.database, files, b.primary, {(b.size == 4096 ? 2048u : 512u) * u64{b.size}, 64u << 20},
                                                       g.memory, g.binding);
    Check(fixed.ok(), "the fixed-root lease admits the file");
    // The shared complete-scan tier and the capture bounds startup uses.
    // SB_NATIVE_NAME_TREES: the production database has the name trees.
    const usize rows = db::kNativeCatalogScanRelationMaximumRows * tier;
    const db::NativeCatalogRelationMemoryLimits limits{b.profile, 1,
                                                       db::NativeCatalogBasePagesFor(b.size, db::kNativeCatalogScanRelationMaximumBytes * tier),
                                                       rows, rows, db::NativeCatalogNavigationLimitsFor(b.size, rows),
                                                       db::NativeNameTreeNavigationLimits(b.size, rows)};
    auto cohort = db::PrepareNativeCatalogCohortRead(limits, g.memory, g.binding);
    Check(cohort.ok(), "cohort workspace");
    // SB_NATIVE_NAME_TREES: the cells too, for the engine's name tree check.
    // The capture's page bounds cover the file: a database larger than the
    // fixture's (1,024 pages at 8 KiB) has more catalog and initial control
    // (allocation map) pages.
    const usize file_pages = b.bytes.size() / b.size;
    const bool larger = file_pages > 1024;
    auto capture = db::PrepareNativeCatalogCapture({4096 * tier, (8u << 20) * tier, 1, 1024, larger ? file_pages : 1024,
                                                    larger ? file_pages : 128, 8192 * tier},
                                                   g.memory, g.binding);
    Check(capture.ok(), "capture workspace");
    const auto read = db::NativeCatalogCohortLeaseReader::Read(*fixed.lease, 256u << 20, cohort.workspace, &capture.capture);
    if (!read.ok())
      std::cerr << "cohort read error=" << int(read.error) << " relation_error=" << int(read.relation_error)
                << " visibility_error=" << int(read.visibility_error) << " role=" << read.failing_role
                << " capture_bound=" << db::NativeCatalogCaptureBoundName(read.capture_bound)
                << " name_tree_error=" << int(read.name_tree_error) << '\n';
    if (!read.ok() && admit_refusal) {
      out.refused = read;
    } else {
    Check(read.ok(), "the committed catalog captures");
    const auto count = capture.capture.rows().size();
    std::vector<std::size_t> order(count), parents(count);
    std::vector<byte> colors(count);
    const ia::NativeCatalogNamespaceWorkspace workspace{order, parents, colors};
    out.full = ia::VerifyNativeCatalogMetadata(capture.capture, workspace);
    out.name_trees = ia::VerifyNativeCatalogNameTrees(capture.capture, workspace);
    out.names = ia::VerifyNativeCatalogNameBindings(capture.capture, order);
    out.security = ia::VerifyNativeCatalogSecurityReferences(capture.capture, order);
    out.profiles = ia::VerifyNativeCatalogNamingProfileReferences(capture.capture, order);
    out.collisions = ia::VerifyNativeCatalogNamingCollisions(capture.capture, workspace);
    const auto coverage = ia::CheckNativeStartupCatalogAllocation(capture.capture, fixed.lease->allocation());
    out.allocation = coverage.ok() && coverage.matched_pages == capture.capture.physical_pages().size();
    }
  }
  Check(device.Close().ok(), "close the verifier's open");
  fs::remove(path);
  return out;
}
// A committed named object: every verifier but audit accepts it, and full
// verification refuses at exactly audit event_binding (W3b-2's flip target).
// [W3b-2b: flipped; see the body: every committed change is audited now.]
// `full_passes`: the audit verifier judges live versions (W3b-2 adds the
// event every change cites); a drop leaves none of the object's live, so full
// verification passes for it.
// `admit_scan_bound`: the startup scan tier bounds a relation at 4 MiB
// (kNativeCatalogScanRelationMaximumBytes); a names relation grown past it
// is refused there, resource_exhausted for role 2, and nothing else is.
void ExpectNamedVerification(const Db& b, const std::string& path, std::size_t definitions, std::string_view label,
                             bool full_passes = false, bool admit_scan_bound = false) {
  // W3b-2b: every transaction writes its catalog.metadata_change event at
  // BEGIN and every definition cites it, so every committed state is audited
  // and FULL verification passes (until W3b-2 it refused at audit
  // event_binding; `full_passes` no longer selects anything). `definitions`
  // counts the named definitions; name verification also counts each event
  // row as an unnamed definition: the events the audit verifier counts beyond
  // the create's construction intent are added.
  (void)full_passes;
  auto v = Verify(b, path, admit_scan_bound);
  // SB_NATIVE_NAME_ROW_V4 (owner Q147 = 1): name rows are about a fifth of
  // their version 3 size, so a names relation grown this far stays inside the
  // 4 MiB scan tier, and the startup capture's own row bound (4,096 rows
  // across all relations) fills first, at the relation read after the names.
  // Owner Q219 = yes (2026-11-15, SB_NATIVE_CATALOG_CAPTURE_BOUND): the result
  // now names the bound, so exactly that is admitted: resource_exhausted,
  // capture_bound rows, while reading role 6 of the catalog (selector 2).
  // Measured 2026-11-15 over all five page sizes: the one refusal is at 8 KiB
  // ("long-named objects past branch splits, committed"); no case reaches the
  // names relation's scan tier any more. The verifiers then run on the
  // TEST-ONLY tier as before. (Was, 46cac9bec: either the names relation past
  // its scan tier, relation_failure / resource_exhausted at role 2, or the
  // capture's resource_exhausted at any role past 2, rows or bytes not told
  // apart; before that, only the names relation past its scan tier.)
  // SB_NAME_KEY_SCOPE_LANGUAGE_NAME (owner 2026-12-17, Q3 = 1): name-tree keys are 16 bytes shorter, so the 8 KiB branch
  // split case needs more named objects (316) before the root splits below it, and the row bound now fills one relation
  // earlier: re-measured 2026-12-18 at 8 KiB (profile 0), resource_exhausted, capture_bound rows, selector 2, ROLE 5; the
  // other page sizes do not refuse. OLD: failing_role == 6 (measured 2026-11-15).
  const auto capture_rows = [&](const db::NativeCatalogCohortInspection& r) {
    return r.error == db::NativeCatalogCohortError::resource_exhausted &&
           r.capture_bound == db::NativeCatalogCaptureBound::rows && r.failing_selector == 2 && r.failing_role == 5;
  };
  if (v.refused && !capture_rows(*v.refused))
    std::cerr << label << ": refused error=" << int(v.refused->error) << " relation_error=" << int(v.refused->relation_error)
              << " capture_bound=" << db::NativeCatalogCaptureBoundName(v.refused->capture_bound)
              << " selector=" << int(v.refused->failing_selector) << " role=" << int(v.refused->failing_role) << '\n';
  if (v.refused) {
    Check(capture_rows(*v.refused),
          std::string(label) + ": refused only by the startup capture's row bound (Q219: rows, role 5; was role 6)");
    std::cout << b.name << " page_size=" << b.size << " " << label
              << ": the startup capture's row bound filled (resource_exhausted, capture_bound=rows, role 5);"
                 " verified again on a TEST-ONLY tier twice its size\n";
    v = Verify(b, path, false, 2);
  }
  if (!v.full.ok())
    std::cerr << label << " full: names=" << int(v.full.names.error) << " indexes=" << int(v.full.indexes.error)
              << " namespaces=" << int(v.full.namespaces.error) << " filespaces=" << int(v.full.filespaces.error)
              << " audit=" << int(v.full.audit.error) << " security=" << int(v.full.security.error)
              << " profiles=" << int(v.full.naming_profiles.error) << " collisions=" << int(v.full.collisions.error)
              << " paths=" << int(v.full.paths.error) << " name_trees=" << int(v.full.name_trees.error) << '\n';
  Check(v.full.ok(), std::string(label) + ": full verification passes (every committed change audited)");
  const std::size_t events = v.full.audit.events ? v.full.audit.events - 1 : 0;
  if (!v.names.ok() || v.names.definitions != definitions + events)
    std::cerr << label << " names=" << int(v.names.error) << " definitions=" << v.names.definitions << " expected "
              << definitions << " + " << events << " events\n";
  Check(v.names.ok() && v.names.definitions == definitions + events, std::string(label) + ": name verification accepts it");
  Check(v.profiles.ok() && v.collisions.ok() && v.security.ok(),
        std::string(label) + ": naming-profile, collision and security verification accept it");
  Check(v.allocation, std::string(label) + ": every captured catalog page is an allocated page the map records");
  Check(v.name_trees.ok() && v.name_trees.present, std::string(label) + ": the name trees agree with the names");
}

// ---- Choosing keys ----------------------------------------------------------------------
// Keys after every key of the definition's relation and of the names relation.
u64 After(const Db& b, std::span<const byte> file, u16 role) {
  u64 ms = 0;
  for (const u16 r : {role, u16{2}}) {
    RoleScope scope(b, r);
    const auto tree = ReadTree(b, file);
    for (const auto& p : tree.pages)
      for (const auto& cell : p.page.cells)
        if (!p.page.tree_level) ms = std::max(ms, Ms(cell.key.row_uuid));
  }
  return ms + 1;
}
Named NamedAfter(const Db& b, std::span<const byte> file, const NameTemplate& t, u16 role, u64 ms, unsigned k, u64 n,
                 const std::string& text) {
  return NamedObject(b, file, t, role, V7(ms + k, 0xa00000 + k), V7(ms + k, 0xb00000 + k), V7(ms + k, 0xc00000 + k), k,
                     n, text);
}
// A definition relation with room for the fixture definition (role 5 first:
// the create keeps its policies there), or nullopt.
std::optional<u16> DefinitionRole(const std::vector<Place>& places) {
  for (const u16 role : {u16{5}, u16{4}, u16{6}})
    if (std::any_of(places.begin(), places.end(), [&](const Place& p) { return p.role == role; })) return role;
  return std::nullopt;
}

// ---- A named object, by state ------------------------------------------------------------
// Returns whether the names relation had room (the later scenarios need a
// committed named object).
bool NamedStates(const Db& b, const NameTemplate& t, u16 role, std::size_t definitions) {
  const auto path = b.Copy(b.bytes, "named.db");
  Session s(b, path);
  Begin(s, 2);
  const auto file = ReadAll(path);
  const auto named = NamedAfter(b, file, t, role, After(b, file, role), 1, 2, "w3b_named_object");
  const auto request = Request(2, named.Rows());
  if (!InsertOracle(b, file, request)) {
    const auto result = Insert(b, s.sink(), request);
    Check((result.error == CE::relation_full || result.error == CE::index_full) && result.writes == 0 &&
              ReadAll(path) == file,
          "no room in the names relation: refused with no write");
    std::cout << b.name << " named page_size=" << b.size << " no room: " << db::CatalogVersionWriteErrorName(result.error)
              << " (W3b-3)\n";
    fs::remove(path);
    return false;
  }
  const auto writes = ExpectInsert(b, s, path, request, "a named object by a transaction in progress");
  Check(writes.size() >= 3, "the definition's leaf, the names' leaf, then their index leaves");
  {
    RoleScope a(b, 2);
    const auto seen = Peek(b, path, named.entry.row_uuid);
    Check(seen.read && !seen.version, "names in progress are not visible");
  }
  Commit(*s.w, s.sink(), 2);
  {
    RoleScope a(b, role);
    PeekSees(b, path, named.definition.row_uuid, named.definition.version_uuid, "the definition, committed");
  }
  {
    RoleScope a(b, 2);
    PeekSees(b, path, named.vector.row_uuid, named.vector.version_uuid, "the vector, committed");
    PeekSees(b, path, named.entry.row_uuid, named.entry.version_uuid, "the entry, committed");
  }
  ExpectNamedVerification(b, path, definitions + 1, "a committed named object");
  // An alias of the same object, same name: admitted (one object).
  Begin(s, 3);
  {
    // Owner Q247 (SB_NATIVE_NAME_DEFINITION_LOCK): ADD NAME writes the
    // object's definition row first. (Was: the alias alone.)
    Touch(b, s.sink(), path, named.definition.metadata.record.header.object_uuid.value, 3, 9601, "an alias");
    const auto now = ReadAll(path);
    const auto alias = Alias(named, t, V7(After(b, now, role), 0xd00001), 2, 3, "w3b_named_object");
    // 3c: native create now writes 34 more objects (the agent config records,
    // named "<policy name> config") and names 66 agent rows by their longer
    // policy/profile names, so at 16 KiB the leaf this alias reaches can be
    // full; then the same insert takes new pages and is checked as a growing
    // insert.
    ExpectInsertOrGrow(b, s, path, Request(3, {alias}), "an alias of the same object, same name", 4);
    Commit(*s.w, s.sink(), 3);
    ExpectNamedVerification(b, path, definitions + 1, "an alias, committed");
  }
  fs::remove(path);
  return true;
}

// ---- New base leaves (W3b-3a) ---------------------------------------------
// Fails the first write outside the allocation map: a crash after a write's
// allocation and before its own plan.
class FailAfterAllocation final : public d::CarefulWriteSink {
 public:
  FailAfterAllocation(d::CarefulWriteSink& inner, u64 map_end) : inner_(inner), map_end_(map_end) {}
  d::BoundedIoResult WriteAt(u64 offset, std::span<const byte> bytes) override {
    if (!failed && offset >= map_end_) {
      failed = true;
      d::BoundedIoResult r;
      r.error = d::BoundedIoError::native_failure;
      r.native_error = EIO;
      r.native_attempted = true;
      return r;
    }
    return inner_.WriteAt(offset, bytes);
  }
  d::BoundedIoResult ReadAt(u64 offset, std::span<byte> bytes) override { return inner_.ReadAt(offset, bytes); }
  d::BoundedIoResult Sync() override { return inner_.Sync(); }
  bool forced_ordered() const noexcept override { return inner_.forced_ordered(); }
  bool failed = false;

 private:
  d::CarefulWriteSink& inner_;
  u64 map_end_;
};
std::vector<db::CatalogNewPageIdentity> PageIds(unsigned k) {
  return {{V7(kT + 700000 + k, 0xe30000 + k), V7(kT + 700000 + k, 0xe40000 + k)}};
}
// Named objects inserted by one transaction until one needs a new base leaf
// of the names relation; then, on a copy of the file before that insert, a
// crash after its allocation: the page is allocated and nothing reaches it
// (wasted space, Q17 = 1), the database verifies, and the insert then
// succeeds on another new page.
void NameGrowth(const Db& b, const NameTemplate& t, u16 role, std::size_t definitions) {
  const auto path = b.Copy(b.bytes, "growth.db");
  Session s(b, path);
  Begin(s, 2);
  std::optional<std::pair<std::vector<byte>, db::CatalogInsertRequest>> grew;
  unsigned k = 1;
  for (; k <= 60 && !grew; ++k) {
    const auto file = ReadAll(path);
    const auto named = NamedAfter(b, file, t, role, After(b, file, role), 40 + k, 2, "w3b_grow_" + std::to_string(k));
    auto r = Request(2, named.Rows());
    r.new_pages = PageIds(k);
    // A second identity: an insert may also split a name-tree leaf before the
    // base leaf this covers fills (SB_CATALOG_OBJECT_CONSTANTS changed the row
    // sizes, and at 16 KiB one such insert needed two pages).
    r.new_pages.push_back(PageIds(200 + k).front());
    // Stop when the writer refuses (an index leaf full first: splits are the
    // next step), found by a trial on a copy.
    if (!InsertOracle(b, file, r)) {
      const auto trial = b.Copy(file, "growth-trial.db");
      Session t2(b, trial, false);
      const auto tried = db::WriteCatalogInsertVersions(t2.sink(), GrowingBinding(b), r);
      fs::remove(trial);
      if (!tried.ok()) {
        std::cout << b.name << " growth page_size=" << b.size << " stops at named object " << k << ": "
                  << db::CatalogVersionWriteErrorName(tried.error) << '\n';
        break;
      }
    }
    const auto pages = ExpectGrowingInsert(b, s.sink(), path, r, "named object " + std::to_string(k));
    // The growth this covers is a new BASE leaf (page type 6), alone. An insert
    // that only splits a name-tree leaf (0x202) comes first at some page sizes
    // (since SB_CATALOG_NO_TEXT_IDENTIFIERS changed the name rows' sizes), so it
    // is inserted and checked like the rest, and the loop goes on.
    if (pages.size() == 1) {
      const auto now = ReadAll(path);
      const auto allocated = AllocationOf(b, now, pages.front());
      if (allocated.record && allocated.record->page_type == 6) grew = std::pair{file, r};
    }
  }
  if (!grew) {
    std::cout << b.name << " growth page_size=" << b.size << " not reached after " << (k - 1)
              << " named objects (the names relation has room, or an index leaf filled first)\n";
    Rollback(*s.w, s.sink(), 2);
    fs::remove(path);
    return;
  }
  const unsigned inserted = k - 1;
  Commit(*s.w, s.sink(), 2);
  ExpectNamedVerification(b, path, definitions + inserted, "named objects past a new base leaf, committed");
  // The crash, on the file as it was before the insert that grew.
  const auto crash = b.Copy(grew->first, "growth-crash.db");
  {
    Session c(b, crash, false);  // transaction 2 still in progress, as it was
    FailAfterAllocation sink(c.sink(), (b.receipt.map_pages + 1) * u64{b.size});
    const auto result = db::WriteCatalogInsertVersions(sink, GrowingBinding(b), grew->second);
    Check(sink.failed && !result.ok() && result.error == CE::write_failed && result.attempted &&
              result.allocated_pages.size() == 1,
          "a failure after the allocation fails the insert, its page allocated");
    const auto after = ReadAll(crash);
    for (u64 p = b.receipt.map_pages + 1; p * b.size < after.size(); ++p)
      Check(std::equal(after.begin() + static_cast<std::ptrdiff_t>(p * b.size), after.begin() + static_cast<std::ptrdiff_t>((p + 1) * b.size),
                       grew->first.begin() + static_cast<std::ptrdiff_t>(p * b.size)),
            "nothing but the allocation map was written");
    const auto record = AllocationOf(b, after, result.allocated_pages.front());
    Check(record.record && record.record->page_type == 6 && record.record->creator_transaction_uuid.is_nil(),
          "the page is allocated to the system, and nothing reaches it");
  }
  // In the copy the earlier named objects' transaction is still in progress,
  // so nothing of them is committed: the database is as created, plus a
  // wasted page.
  ExpectNamedVerification(b, crash, definitions, "a crash after an allocation (the page is wasted space)", true);
  {
    Session c(b, crash, false);
    auto again = grew->second;
    again.new_pages = PageIds(99);
    const auto pages = ExpectGrowingInsert(b, c.sink(), crash, again, "the insert after the crash");
    Check(pages.size() == 1, "the insert after the crash takes another new page");
  }
  fs::remove(crash);
  fs::remove(path);
  std::cout << b.name << " growth page_size=" << b.size << " new base leaf after " << inserted << " named objects\n";
}

// SB_CATALOG_LEAF_SPLIT (W3b-3a-2): named objects in one scope, by one
// transaction, until the authoritative name tree splits a leaf in the middle
// of the tree (the names sort together, among other names): the old leaf,
// the new leaf, the old right neighbour and the parent all change. Every
// insert is checked byte for byte; committed, the database verifies (names,
// paths, the trees' cells against their rows, allocation coverage).
void NameSplits(const Db& b, const NameTemplate& t, u16 role, std::size_t definitions) {
  const auto path = b.Copy(b.bytes, "name-splits.db");
  Session s(b, path);
  Begin(s, 2);
  const auto zero = d::DecodeFilespacePageZero(b.bytes.data(), d::FilespacePageZeroRegionBytes(b.size));
  Check(zero.ok(), "page zero decodes");
  Uuid authoritative{};
  for (const auto& r : zero.record->roots)
    if (r.kind == 22) authoritative = r.object_uuid;
  std::optional<u64> mid;
  unsigned k = 1, added = 0;
  for (; k <= 200 && !mid; ++k) {
    const auto file = ReadAll(path);
    const auto named = NamedAfter(b, file, t, role, After(b, file, role), 300 + k, 2, "w3b_split_" + std::to_string(1000 + k));
    auto r = Request(2, named.Rows());
    for (unsigned i = 0; i < 6; ++i)
      r.new_pages.push_back({V7(kT + 900000 + 10 * k + i, 0xe90000 + k), V7(kT + 900000 + 10 * k + i, 0xea0000 + k)});
    if (!InsertOracle(b, file, r)) {
      const auto trial = b.Copy(file, "name-splits-trial.db");
      Session t2(b, trial, false);
      const auto tried = db::WriteCatalogInsertVersions(t2.sink(), GrowingBinding(b), r);
      fs::remove(trial);
      if (!tried.ok()) {
        std::cout << b.name << " name splits page_size=" << b.size << " stop at named object " << k << ": "
                  << db::CatalogVersionWriteErrorName(tried.error) << '\n';
        break;
      }
    }
    const auto pages = ExpectGrowingInsert(b, s.sink(), path, r, "named object " + std::to_string(k));
    added += static_cast<unsigned>(pages.size());
    const auto now = ReadAll(path);
    for (const auto page : pages) {
      if (TypeAt(b, now, page) != 0x202) continue;
      const auto tree_page = pg::DecodeNativeBtreePage(PageOf(now, page, b.size));
      if (tree_page.ok() && tree_page.page->dependencies.index_uuid == authoritative && tree_page.page->right) mid = page;
    }
  }
  if (!mid) {
    std::cout << b.name << " name splits page_size=" << b.size << " no mid-tree split after " << (k - 1) << " named objects\n";
    Rollback(*s.w, s.sink(), 2);
    fs::remove(path);
    return;
  }
  {
    // The neighbour's left link names the new leaf.
    const auto now = ReadAll(path);
    const auto page = pg::DecodeNativeBtreePage(PageOf(now, *mid, b.size));
    const auto next = pg::DecodeNativeBtreePage(PageOf(now, page.page->right->page_number, b.size));
    Check(next.ok() && next.page->left && next.page->left->page_number == *mid,
          "the old right neighbour's left link names the new leaf");
  }
  Commit(*s.w, s.sink(), 2);
  ExpectNamedVerification(b, path, definitions + (k - 1), "named objects past a mid-tree split, committed");
  fs::remove(path);
  std::cout << b.name << " name splits page_size=" << b.size << " mid-tree split after " << (k - 1)
            << " named objects, " << added << " pages added\n";
}

// The name tree of page-zero root `kind` (22 authoritative, 23 UUID-to-name)
// read whole by the production device reader
// (ReadNativeBtreeTreeFromOpenDevices): its leaf cells, or nullopt when it does
// not read.
std::optional<std::size_t> ProductionNameTreeCells(const Db& b, std::span<const byte> file, u16 kind) {
  const auto zero = d::DecodeFilespacePageZero(file.data(), d::FilespacePageZeroRegionBytes(b.size));
  Check(zero.ok(), "page zero decodes");
  u64 root_page = 0;
  for (const auto& r : zero.record->roots)
    if (r.kind == kind) root_page = r.page_number;
  const auto root = pg::DecodeNativeBtreePage(PageOf(file, root_page, b.size));
  Check(root.ok(), "the name tree root decodes");
  const auto path = b.Copy(std::vector<byte>(file.begin(), file.end()), "name-tree-read.db");
  std::optional<std::size_t> out;
  {
    d::FileDevice device;
    Check(device.Open(path, d::FileOpenMode::open_existing_read_only).ok(), "the tree reader's read-only open");
    const std::vector<d::NativeFilespaceDevice> devices{{b.primary, b.profile, &device}};
    const d::NativePageReference ref{b.primary, root_page, root.page->header.page_generation, b.profile};
    const auto read = pg::ReadNativeBtreeTreeFromOpenDevices(b.database, devices, ref, root.page->dependencies, file.size());
    if (read.ok()) {
      std::size_t cells = 0;
      for (const auto leaf : read.leaves) cells += read.pages[leaf].page->cells.size();
      out = cells;
    } else {
      std::cerr << "name tree " << kind << " device read error=" << int(read.error) << '\n';
    }
    Check(device.Close().ok(), "close the tree reader's open");
  }
  fs::remove(path);
  return out;
}
u64 NameRootPage(const Db& b, std::span<const byte> file, u16 kind) {
  const auto zero = d::DecodeFilespacePageZero(file.data(), d::FilespacePageZeroRegionBytes(b.size));
  Check(zero.ok(), "page zero decodes");
  for (const auto& r : zero.record->roots)
    if (r.kind == kind) return r.page_number;
  Check(false, "the name tree root");
  return 0;
}
// The highest level of a page of the tree that a sibling link names and no
// parent lists (a split left unfinished), or -1.
int UnlistedLevel(const Db& b, std::span<const byte> file, u64 root_page) {
  const auto tree = ReadTreeAt(b, file, root_page);
  std::set<u64> listed;
  for (const auto& p : tree.pages) listed.insert(p.number);
  int level = -1;
  for (const auto& p : tree.pages)
    if (p.page.right && !listed.contains(p.page.right->page_number)) {
      const auto lag = pg::DecodeNativeBtreePage(PageOf(file, p.page.right->page_number, b.size));
      Check(lag.ok(), "an unlisted page decodes");
      level = std::max<int>(level, lag.page->tree_level);
    }
  return level;
}
// SB_CATALOG_SPLIT_LAG over branch splits (owner Q45 = 1, Q46 = 1): the
// long-named insert that split a branch, again on copies of the file before
// it, by a fresh transaction, failing each of its writes in turn (a crash at
// that point). Every time both name trees still read through the production
// device reader with their cells unchanged or the new one added; the failed
// transaction rolls back; the next long-named insert, by another transaction,
// completes any unfinished split (refusing nothing), commits, and then no
// page of either tree is reachable by a sibling link only, and both trees
// read with one cell more. Returns the highest level a failure point left
// unlisted (-1 for none).
int NameBranchCrashes(const Db& b, const NameTemplate& t, u16 role, std::span<const byte> pre, unsigned k, std::size_t length,
                      const char* what) {
  unsigned failures = 0, unfinished = 0;
  int highest = -1;
  const auto cells = [&](std::span<const byte> f) {
    return std::pair{ProductionNameTreeCells(b, f, 22), ProductionNameTreeCells(b, f, 23)};
  };
  const auto before = cells(pre);
  Check(before.first && before.second, std::string(what) + ": both name trees read before the insert");
  for (u32 w = 1; w <= 64; ++w) {
    const auto copy = b.Copy(std::vector<byte>(pre.begin(), pre.end()), "name-branch-crash.db");
    Session c(b, copy);  // restart: transaction 2 was in progress, now dead
    Begin(c, 3);
    auto file = ReadAll(copy);
    std::string text = "w3b_branch_" + std::to_string(10000 + k) + "_";
    text.resize(length, 'x');
    const auto named = NamedAfter(b, file, t, role, After(b, file, role), 2000 + k, 3, text);
    auto r = Request(3, named.Rows());
    for (unsigned i = 0; i < 8; ++i)
      r.new_pages.push_back({V7(kT + 970000 + 10 * w + i, 0xf10000 + w), V7(kT + 970000 + 10 * w + i, 0xf20000 + w)});
    KindFaultSink sink(c.sink(), KindFaultSink::Kind::write, w);
    const auto result = db::WriteCatalogInsertVersions(sink, GrowingBinding(b), r);
    if (result.ok()) {
      fs::remove(copy);
      break;
    }
    ++failures;
    Rollback(*c.w, c.sink(), 3);
    const auto crashed = ReadAll(copy);
    const int lag = std::max(UnlistedLevel(b, crashed, NameRootPage(b, crashed, 22)), UnlistedLevel(b, crashed, NameRootPage(b, crashed, 23)));
    if (lag >= 0) ++unfinished;
    highest = std::max(highest, lag);
    const auto seen = cells(crashed);
    Check(seen.first && seen.second, std::string(what) + ": after a failed write " + std::to_string(w) + " both name trees read");
    const std::size_t per = *before.second / *before.first;
    Check(*seen.first >= *before.first && *seen.first <= *before.first + 1 && *seen.second >= *before.second &&
              *seen.second <= *before.second + per,
          std::string(what) + ": after a failed write " + std::to_string(w) + " the trees hold their cells, the new one at most");
    Begin(c, 4);
    file = ReadAll(copy);
    std::string next_text = "w3b_branch_next_" + std::to_string(10000 + k) + "_";
    next_text.resize(length, 'y');
    const auto next_named = NamedAfter(b, file, t, role, After(b, file, role), 2600 + k, 4, next_text);
    auto next = Request(4, next_named.Rows());
    for (unsigned i = 0; i < 8; ++i)
      next.new_pages.push_back({V7(kT + 990000 + 10 * w + i, 0xf30000 + w), V7(kT + 990000 + 10 * w + i, 0xf40000 + w)});
    const auto completed = db::WriteCatalogInsertVersions(c.sink(), GrowingBinding(b), next);
    if (!completed.ok()) std::cerr << what << " after failed write " << w << ": " << db::CatalogVersionWriteErrorName(completed.error) << '\n';
    Check(completed.ok(), std::string(what) + ": the next insert succeeds after failed write " + std::to_string(w));
    Commit(*c.w, c.sink(), 4);
    const auto after = ReadAll(copy);
    Check(UnlistedLevel(b, after, NameRootPage(b, after, 22)) < 0 && UnlistedLevel(b, after, NameRootPage(b, after, 23)) < 0,
          std::string(what) + ": the next write completes an unfinished split");
    const auto now = cells(after);
    Check(now.first && now.second && *now.first >= *before.first + 1 && *now.second >= *before.second + per,
          std::string(what) + ": after the next insert both trees read with its cell");
    fs::remove(copy);
  }
  Check(failures > 0 && unfinished > 0, std::string(what) + ": some failure points leave a split unfinished, and they are survived");
  std::cout << b.name << " " << what << " crashes page_size=" << b.size << " failure points " << failures << ", " << unfinished
            << " leaving a split unfinished, highest unlisted level " << highest << '\n';
  return highest;
}

// SB_CATALOG_BRANCH_SPLIT (W3b-3b-2, owner Q46 = 1): named objects whose
// names are as long as the identifier profile admits (up to 240 bytes), so
// the authoritative name tree's separators are long and its branches fill:
// inserted by one transaction until a branch below the root splits (after the
// root branch itself has split, keeping its page one level higher), or 600
// objects. Every insert is checked byte for byte; committed, the database
// verifies.
void NameBranchSplits(const Db& b, const NameTemplate& t, u16 role, std::size_t definitions) {
  const auto path = b.Copy(b.bytes, "name-branches.db");
  Session s(b, path);
  Begin(s, 2);
  const auto zero = d::DecodeFilespacePageZero(b.bytes.data(), d::FilespacePageZeroRegionBytes(b.size));
  Check(zero.ok(), "page zero decodes");
  u64 root_page = 0;
  Uuid authoritative{};
  for (const auto& r : zero.record->roots)
    if (r.kind == 22) {
      authoritative = r.object_uuid;
      root_page = r.page_number;
    }
  const std::size_t limit = t.identifier.maximum_identifier_length ? t.identifier.maximum_identifier_length : 240;
  const std::size_t length = std::min<std::size_t>(limit, 240);
  bool root_grew = false, branch_split = false;
  unsigned k = 1, grew_at = 0;
  const auto root_level = [&](std::span<const byte> file) {
    return pg::DecodeNativeBtreePage(PageOf(file, root_page, b.size)).page->tree_level;
  };
  const auto initial_level = root_level(b.bytes);
  std::cout << b.name << " branch splits page_size=" << b.size << " pages=" << b.bytes.size() / b.size
            << " identifier profile maximum length " << t.identifier.maximum_identifier_length << '\n';
  std::vector<byte> pre_root, pre_branch;
  unsigned root_k = 0, branch_k = 0;
  const auto cells_before = std::pair{ProductionNameTreeCells(b, b.bytes, 22), ProductionNameTreeCells(b, b.bytes, 23)};
  Check(cells_before.first && cells_before.second, "both name trees read through the production device reader");
  for (; k <= 2000 && !branch_split; ++k) {
    const auto file = ReadAll(path);
    std::string text = "w3b_branch_" + std::to_string(10000 + k) + "_";
    text.resize(length, 'x');
    const auto named = NamedAfter(b, file, t, role, After(b, file, role), 2000 + k, 2, text);
    auto r = Request(2, named.Rows());
    for (unsigned i = 0; i < 8; ++i)
      r.new_pages.push_back({V7(kT + 950000 + 10 * k + i, 0xef0000 + k), V7(kT + 950000 + 10 * k + i, 0xf00000 + k)});
    if (!InsertOracle(b, file, r)) {
      const auto trial = b.Copy(file, "name-branches-trial.db");
      Session t2(b, trial, false);
      const auto tried = db::WriteCatalogInsertVersions(t2.sink(), GrowingBinding(b), r);
      fs::remove(trial);
      if (!tried.ok()) {
        std::cout << b.name << " branch splits page_size=" << b.size << " stop at named object " << k << ": "
                  << db::CatalogVersionWriteErrorName(tried.error) << '\n';
        break;
      }
    }
    const auto pages = ExpectGrowingInsert(b, s.sink(), path, r, "long-named object " + std::to_string(k));
    const auto now = ReadAll(path);
    const bool grew = root_level(now) > root_level(file);
    unsigned branches = 0;
    for (const auto page : pages)
      if (TypeAt(b, now, page) == 0x201 &&
          pg::DecodeNativeBtreePage(PageOf(now, page, b.size)).page->dependencies.index_uuid == authoritative)
        ++branches;
    // A root-branch split adds two branches and a level; a branch split below
    // the root adds one branch and no level.
    if (grew && root_level(now) >= 2 && !root_grew) {
      root_grew = true;
      grew_at = k;
      Check(branches == 2, "a root-branch split adds two branches under the kept root");
      pre_root = file;
      root_k = k;
    }
    if (branches && !grew && !branch_split) {
      branch_split = true;
      pre_branch = file;
      branch_k = k;
    }
  }
  std::cout << b.name << " branch splits page_size=" << b.size << " name length " << length << ": root "
            << (root_grew ? "grew to level 2 at named object " + std::to_string(grew_at) : std::string("did not grow"))
            << ", branch split below the root " << (branch_split ? "yes" : "no") << " after " << (k - 1) << " named objects\n";
  Check(root_grew && branch_split, "long names split the root branch and a branch below it");
  Commit(*s.w, s.sink(), 2);
  const auto final_file = ReadAll(path);
  const auto cells_after = std::pair{ProductionNameTreeCells(b, final_file, 22), ProductionNameTreeCells(b, final_file, 23)};
  if (cells_after.first && cells_after.second)
    std::cout << b.name << " name tree cells before " << *cells_before.first << "/" << *cells_before.second << " after "
              << *cells_after.first << "/" << *cells_after.second << " for " << (k - 1) << " named objects\n";
  // The UUID-to-name tree holds two cells per name entry (2,126 for the
  // create's 1,063 at 8 KiB), the authoritative tree one.
  const std::size_t per = *cells_before.second / *cells_before.first;
  Check(per * *cells_before.first == *cells_before.second, "the UUID-to-name tree holds a whole number of cells per entry");
  Check(cells_after.first && cells_after.second && *cells_after.first == *cells_before.first + (k - 1) &&
            *cells_after.second == *cells_before.second + per * (k - 1),
        "committed, both name trees read through the production device reader with each named object's cells");
  ExpectNamedVerification(b, path, definitions + (k - 1), "long-named objects past branch splits, committed", false, true);
  NameBranchCrashes(b, t, role, pre_root, root_k, length, "root-branch split");
  const auto lag = NameBranchCrashes(b, t, role, pre_branch, branch_k, length, "branch split");
  Check(lag >= 1, "some failure point of a branch split leaves a branch unlisted, and it is survived");
  fs::remove(path);
}

// ---- Name successors (N4a) ---------------------------------------------------------------
// The file after a name row's successor: the row placed as the version
// writer's oracle places it, its envelope bound there; the base version's
// cells stamped with the transaction in each tree that holds one; a version
// that is not a drop given its own cells.
struct NameSuccessorExpected {
  std::vector<byte> file;
  std::size_t writes = 0;
  std::set<u64> pages;  // step4-open3: every page the successor writes (outside the allocation map)
};
// `new_pages`: the pages the writer allocated (SB_CATALOG_NEW_PAGES), taken in
// order with the request's page identities. When no leaf has room the first is
// a new base leaf: a sibling's header and body identity with this page's
// number, the request's first page UUID and generation 1, holding the version,
// and the version gets its own cell in the names relation's row-UUID tree.
// step4-open3: every tree cell the successor adds (that row-UUID cell, the new
// name's cells in the two name trees) goes in through OracleTree, the insert
// oracle's tree model written over the file (native_catalog_insert_writer_test:
// leaf, root-leaf and branch splits), taking the remaining allocated pages in
// the writer's order (the base leaf, the row-UUID cell, then the stamps, the
// authoritative tree, the UUID-to-name tree); nullopt when a cell does not fit
// and no page is left, or when the writer allocated a page this did not take.
// `base_room`, when given, says whether a reached base leaf had room for the
// version (whatever its tree cells need).
// `link_pages`, when given (2026-12-29, comment_insert_0 under the header +112
// policy-snapshot create image): the base leaves of every version one cascade
// write supersedes together. The writer (PlaceSuccs, native_catalog_version_
// writer.cpp) writes a page that carries a forward link after every other
// page, so it never places ANOTHER version of the same write on such a page
// (only a version on its own predecessor's page); a model that places a
// cascade's drops one at a time must say which pages those are. (Was: no such
// rule; a drop whose only roomy leaf held a sibling drop's base was placed
// there, where the writer takes a new base leaf.)
std::optional<NameSuccessorExpected> NameSuccessorOracle(const Db& b, std::span<const byte> before,
                                                         const db::CatalogVersionRequest& r,
                                                         std::span<const u64> new_pages = {},
                                                         bool* base_room = nullptr,
                                                         const std::set<u64>* link_pages = nullptr) {
  RoleScope scope(b, 2);
  const auto rel = ReadRelation(b, before);
  const auto versions = rel.Versions(r.row_uuid);
  Check(!versions.empty(), "the name row exists");
  const u64 newest = rel.Row(versions.front()).row_version;
  const auto base = rel.Find(r.predecessor_version_uuid);
  const auto finished = [&](const LeafSeen& l) {
    auto m = r.metadata;
    u32 slot = 0;
    for (const auto& x : l.leaf.body.rows) slot = std::max(slot, x.stable_slot_id);
    const c::CatalogNameVersionBinding at{
        {UuidKind::database, l.leaf.header.database_uuid}, {UuidKind::filespace, l.leaf.header.filespace_uuid},
        {UuidKind::row, r.row_uuid}, {UuidKind::row, r.version_uuid}, m.record.header.object_uuid,
        {UuidKind::transaction, r.transaction_uuid}, l.page, slot + 1, l.leaf.header.page_generation, newest + 1,
        r.transaction_order, m.catalog_generation};
    const auto envelope = c::EncodeCatalogNameEnvelope({at, *r.name});
    Check(envelope.ok(), "the expected successor envelope encodes");
    m.record.payload.assign(envelope.bytes.begin(), envelope.bytes.end());
    return m;
  };
  std::optional<u64> target;
  if (rel.At(base.first).leaf.body.free_space_bytes >= RowBytes(finished(rel.At(base.first)))) target = base.first;
  for (const auto& l : rel.leaves)
    if (!target && l.page != base.first && !(link_pages && link_pages->contains(l.page)) &&
        l.leaf.body.free_space_bytes >= RowBytes(finished(l)))
      target = l.page;
  if (base_room) *base_room = target.has_value();
  std::size_t taken = 0;
  std::optional<LeafSeen> fresh;
  if (!target && !new_pages.empty()) {
    const auto new_page = new_pages.front();
    taken = 1;
    LeafSeen l;
    l.page = new_page;
    l.leaf.header = rel.leaves.front().leaf.header;
    l.leaf.header.page_uuid = r.new_pages.front().page_uuid;
    l.leaf.header.page_number = new_page;
    l.leaf.header.page_generation = 1;
    l.leaf.body = rel.leaves.front().leaf.body;
    l.leaf.body.rows.clear();
    l.leaf.body.page_number = new_page;
    l.leaf.body.page_generation = 1;
    fresh = std::move(l);
    target = new_page;
  }
  if (!target) return std::nullopt;
  const auto& target_leaf = fresh ? *fresh : rel.At(*target);
  auto link = rel.At(base.first).leaf;
  link.body.rows[base.second].next_version_uuid = r.version_uuid;
  link.body.rows[base.second].next_row_version = newest + 1;
  auto into = *target == base.first ? link : target_leaf.leaf;
  const auto final_metadata = finished(target_leaf);
  pg::RowDataRecord row;
  row.row_uuid = {UuidKind::row, r.row_uuid};
  row.version_uuid = r.version_uuid;
  row.previous_version_uuid = r.predecessor_version_uuid;
  row.transaction_uuid = {UuidKind::transaction, r.transaction_uuid};
  row.local_transaction_id = r.transaction_order;
  row.row_version = newest + 1;
  row.previous_row_version = rel.Row(base).row_version;
  row.storage_generation = into.header.page_generation;
  u32 slot = 0;
  for (const auto& x : into.body.rows) slot = std::max(slot, x.stable_slot_id);
  row.stable_slot_id = slot + 1;
  const auto encoded = c::EncodeCatalogMetadataVersion(final_metadata);
  Check(encoded.ok(), "the successor metadata encodes");
  scratchbird::core::datatypes::DatatypeBinaryValue cell;
  cell.type_id = scratchbird::core::datatypes::CanonicalTypeId::binary;
  cell.payload = encoded.bytes;
  row.cells = {{1, std::move(cell), {}}};
  into.body.rows.push_back(std::move(row));
  NameSuccessorExpected out;
  out.file.assign(before.begin(), before.end());
  const auto put_leaf = [&](const db::NativeCatalogLeafPage& page) {
    const auto image = db::EncodeNativeCatalogLeaf(page);
    Check(image.ok(), "the expected leaf encodes");
    std::copy(image.bytes.begin(), image.bytes.end(), out.file.begin() + static_cast<std::ptrdiff_t>(page.header.page_number * b.size));
    ++out.writes;
    out.pages.insert(page.header.page_number);
  };
  put_leaf(into);
  if (*target != base.first) put_leaf(link);
  std::set<u64> tree_pages_changed;
  // step4-open3: a cell into the tree rooted at `root`, as read from the file
  // as it stands, through the insert oracle's tree model (splits taking the
  // allocated pages left, in order); its changed and added pages written.
  const auto insert_cell = [&](u64 root, pg::NativeBtreeCell entry) {
    OracleTree oracle{b, out.file, ReadTreeAt(b, out.file, root), new_pages,
                      std::span<const db::CatalogNewPageIdentity>(r.new_pages), taken, {}};
    if (!oracle.Insert(std::move(entry))) return false;
    for (const auto i : oracle.changed) {
      const auto image = pg::EncodeNativeBtreePage(oracle.tree.pages[i].page);
      Check(image.ok(), "the expected tree page encodes");
      std::copy(image.bytes.begin(), image.bytes.end(),
                out.file.begin() + static_cast<std::ptrdiff_t>(oracle.tree.pages[i].number * b.size));
      tree_pages_changed.insert(oracle.tree.pages[i].number);
    }
    return true;
  };
  // A version on a new leaf: its own cell in the row-UUID tree, after the
  // leaves (the tree read here is the file's as it stands).
  if (fresh) {
    pg::NativeBtreeCell entry;
    entry.key = KeyOf(r.row_uuid, r.version_uuid);
    entry.base_page = d::NativePageReference{b.primary, fresh->page, 1, b.profile};
    entry.creator_local_transaction_id = r.transaction_order;
    if (!insert_cell(HeadPage(b, out.file), std::move(entry))) return std::nullopt;
  }
  // The trees.
  const auto zero = d::DecodeFilespacePageZero(out.file.data(), d::FilespacePageZeroRegionBytes(b.size));
  Check(zero.ok(), "page zero decodes");
  const auto root_of = [&](u16 kind) -> std::optional<u64> {
    for (const auto& root : zero.record->roots) if (root.kind == kind) return root.page_number;
    return std::nullopt;
  };
  const auto first = root_of(22), second = root_of(23);
  Check(first.has_value() && second.has_value(), "the production database has both name trees");
  const auto put_tree = [&](u64 number, const pg::NativeBtreePage& page) {
    const auto image = pg::EncodeNativeBtreePage(page);
    Check(image.ok(), "the expected tree page encodes");
    std::copy(image.bytes.begin(), image.bytes.end(), out.file.begin() + static_cast<std::ptrdiff_t>(number * b.size));
    tree_pages_changed.insert(number);
  };
  for (unsigned t = 0; t < 2; ++t) {
    if (t == 0 && !std::holds_alternative<c::CatalogNameEntry>(*r.name)) continue;
    auto tree = ReadTreeAt(b, out.file, t ? *second : *first);
    bool stamped = false;
    for (const auto i : tree.leaves) {
      auto& page = tree.pages[i];
      for (auto& cell : page.page.cells)
        if (cell.key.version_uuid == r.predecessor_version_uuid && cell.key.row_uuid == r.row_uuid) {
          cell.superseding_local_transaction_id = r.transaction_order;
          put_tree(page.number, page.page);
          stamped = true;
          break;
        }
      if (stamped) break;
    }
    Check(stamped, "the base version's cell is found to stamp");
  }
  if (!r.metadata.record.header.deleted) {
    std::deque<c::CatalogNamePayload> keep;
    c::CatalogNameIndex names;
    const auto stored = NamesOf(b, out.file);
    for (const auto& v : stored.vectors) names.Add(c::BorrowCatalogNamePayload(keep.emplace_back(v)));
    for (const auto& e : stored.entries) names.Add(c::BorrowCatalogNamePayload(keep.emplace_back(e)));
    names.Add(c::BorrowCatalogNamePayload(*r.name));
    struct Planned { unsigned tree; std::vector<byte> key, payload; };
    std::vector<Planned> cells;
    const auto view = c::BorrowCatalogNamePayload(*r.name);
    if (const auto* v = std::get_if<c::CatalogNameVectorView>(&view)) {
      const auto kind = std::optional{v->object_kind};
      Check(c::IsKnownCatalogRecordKind(*kind), "the vector's kind is a record kind");
      cells.push_back({1, c::CatalogNameUuidTreeVectorKey(v->object_uuid.value, *kind), c::CatalogNameUuidTreeVectorPayload(*v)});
    } else {
      const auto& e = std::get<c::CatalogNameEntryView>(view);
      const auto kind = std::optional{e.object_kind};
      Check(c::IsKnownCatalogRecordKind(*kind), "the entry's kind is a record kind");
      const auto path = c::ResolveCatalogNamePath(e, names);
      Check(path.ok(), "the successor's path resolves for the oracle");
      // SB_NATIVE_NAME_ROW_V4 (owner Q147 = 1, Q158 = 1): the key's own lane
      // derived from the raw text; the UUID-to-name payload the entry UUID.
      // (Was: the stored key; the path's display components.)
      const auto own = OwnLaneText(e);
      cells.push_back({0, c::CatalogNameAuthoritativeTreeKey(e, AsLane(own), *kind), c::CatalogNameAuthoritativeTreePayload(e)});
      cells.push_back({1, c::CatalogNameUuidTreeEntryKey(e, *kind), c::CatalogNameUuidTreeEntryPayload(e)});
    }
    for (auto& planned : cells) {
      pg::NativeBtreeCell entry;
      entry.key.encoded_key = std::move(planned.key);
      entry.key.row_uuid = r.row_uuid;
      entry.key.version_uuid = r.version_uuid;
      entry.base_page = d::NativePageReference{b.primary, *target, into.header.page_generation, b.profile};
      entry.creator_local_transaction_id = r.transaction_order;
      entry.payload = std::move(planned.payload);
      if (!insert_cell(planned.tree ? *second : *first, std::move(entry))) return std::nullopt;
    }
  }
  if (taken != new_pages.size()) return std::nullopt;  // the writer added a page the oracle did not need
  out.writes += tree_pages_changed.size();
  out.pages.insert(tree_pages_changed.begin(), tree_pages_changed.end());
  return out;
}
// False when no leaf of the names relation has room for the version: the
// writer then refuses relation_full with no write (new pages: W3b-3).
// SB_CATALOG_NEW_PAGES (W3b-3a): when no leaf has room the version goes on a
// new base leaf; the oracle is then given the page the writer allocated, whose
// record is checked on its own (the system's: no creator; the lowest free
// slot; type, owner, identities, generation 1), and the map pages are taken
// from the file once their one record is.
// step4-open3: the writer may also allocate tree pages, for splits of the
// row-UUID tree or the name trees the version's cells reach (or only those,
// when a base leaf has room): the oracle is given every allocated page in
// order; each one's record is checked (the first a base leaf of the names
// relation when no leaf had room, the rest tree pages of the tree that split).
// The writes are checked page by page through a recording sink: the
// allocations' map writes first (one or two each), then exactly the pages the
// oracle changed, each once; every base leaf before any tree page; and no
// existing page written before a new page it now names (SB_CATALOG_SPLIT_LAG:
// a page a split added is durable before anything points at it).
bool ExpectNameSuccessor(const Db& b, Session& s, const std::string& path, const db::CatalogVersionRequest& r,
                         std::string_view label, std::size_t* split_pages = nullptr) {
  const std::string what(label);
  if (split_pages) *split_pages = 0;
  const auto before = ReadAll(path);
  const auto in_place = NameSuccessorOracle(b, before, r);
  InsertRecordingSink recording(s.sink());
  const auto result = db::WriteCatalogSuccessorVersion(recording, GrowingBinding(b), r);
  if (!result.ok()) std::cerr << label << ": " << db::CatalogVersionWriteErrorName(result.error) << '\n';
  Check(result.ok(), what + ": the successor is written");
  const auto after = ReadAll(path);
  if (in_place) {
    Check(result.allocated_pages.empty(), what + ": no page is added while a leaf has room");
    Check(result.writes == in_place->writes, what + ": one write per changed page");
    Check(after == in_place->file, what + ": the file is the oracle's");
    return true;
  }
  const auto& allocated = result.allocated_pages;
  Check(!allocated.empty() && allocated.size() <= r.new_pages.size(), what + ": pages are added, one per page identity at most");
  bool base_room = false;
  auto expected = NameSuccessorOracle(b, before, r, allocated, &base_room);
  Check(expected.has_value(), what + ": the oracle places the version and its cells on the pages the writer added");
  Check(AllocationOf(b, before, allocated.front()).lower_all_allocated, what + ": the lowest free slot");
  std::size_t tree_pages = 0;
  for (std::size_t i = 0; i < allocated.size(); ++i) {
    const auto page = allocated[i];
    const auto was = AllocationOf(b, before, page);
    const auto now = AllocationOf(b, after, page);
    Check(!was.record, what + ": a free slot, now a page");
    Uuid owner{};
    u32 type = 0;
    if (i == 0 && !base_room) {
      RoleScope scope(b, 2);
      type = 6;
      owner = b.Relation().relation_uuid;
    } else {
      const auto tree_page = pg::DecodeNativeBtreePage(PageOf(after, page, b.size));
      Check(tree_page.ok() && (tree_page.page->header.page_type == 0x202 || tree_page.page->header.page_type == 0x201) &&
                tree_page.page->header.page_generation == 1 && tree_page.page->creator_transaction_uuid.is_nil() &&
                !tree_page.page->creator_local_transaction_id,
            what + ": a new tree page (a leaf or a branch) of a split, the system's");
      type = tree_page.page->header.page_type;
      owner = tree_page.page->dependencies.index_uuid;
      ++tree_pages;
    }
    Check(now.record && now.record->page_type == type && now.record->owner_uuid == owner &&
              now.record->page_uuid == r.new_pages[i].page_uuid && now.record->allocation_uuid == r.new_pages[i].allocation_uuid &&
              now.record->creator_transaction_uuid.is_nil() && !now.record->creator_local_transaction_id &&
              now.record->creator_operation_uuid.is_nil() && now.record->page_generation == 1,
          what + ": the system's allocation record for new page " + std::to_string(i));
  }
  // The writes, page by page.
  std::vector<u64> written;
  std::size_t map_writes = 0;
  for (const auto offset : recording.offsets) {
    const u64 page = offset / b.size;
    if (page >= 1 && page <= b.receipt.map_pages) {
      // An allocation's record or state, within a map page.
      Check(written.empty(), what + ": the allocations' map writes come first");
      ++map_writes;
    } else {
      Check(offset % b.size == 0, what + ": whole-page writes outside the allocation map");
      written.push_back(page);
    }
  }
  Check(map_writes >= allocated.size() && map_writes <= 2 * allocated.size(),
        what + ": one or two map writes per allocation");
  Check(result.writes == map_writes + written.size(), what + ": the writes the result counts are the writes made");
  Check(written.size() == expected->writes && std::set<u64>(written.begin(), written.end()) == expected->pages,
        what + ": exactly the pages the oracle changed, each written once");
  std::map<u64, std::size_t> order;
  for (std::size_t i = 0; i < written.size(); ++i) order[written[i]] = i;
  const std::set<u64> added(allocated.begin(), allocated.end());
  std::optional<std::size_t> last_leaf, first_tree;
  for (std::size_t i = 0; i < written.size(); ++i) {
    const auto header = d::DecodeNativeCommonPageHeader(after.data() + written[i] * b.size, 128);
    Check(header.ok(), what + ": a written page's header decodes");
    if (header.header->page_type == 6) {
      last_leaf = i;
      continue;
    }
    if (!first_tree) first_tree = i;
    if (added.contains(written[i])) continue;
    // An existing tree page: every new page it names was written before it.
    const auto page = pg::DecodeNativeBtreePage(PageOf(after, written[i], b.size));
    Check(page.ok(), what + ": a written tree page decodes");
    std::vector<d::NativePageReference> refs;
    for (const auto& ref : {page.page->first_child, page.page->left, page.page->right, page.page->parent})
      if (ref) refs.push_back(*ref);
    for (const auto& cell : page.page->cells)
      if (cell.child) refs.push_back(*cell.child);
    for (const auto& ref : refs)
      if (added.contains(ref.page_number))
        Check(order.contains(ref.page_number) && order.at(ref.page_number) < i,
              what + ": a new page is written before an existing page that names it");
  }
  Check(!last_leaf || !first_tree || *last_leaf < *first_tree, what + ": every base leaf before any tree page");
  for (u64 m = 1; m <= b.receipt.map_pages; ++m)
    std::copy(after.begin() + static_cast<std::ptrdiff_t>(m * b.size), after.begin() + static_cast<std::ptrdiff_t>((m + 1) * b.size),
              expected->file.begin() + static_cast<std::ptrdiff_t>(m * b.size));
  Check(after == expected->file, what + ": the file is the oracle's");
  if (split_pages) *split_pages = tree_pages;
  std::cout << b.name << " name successor page_size=" << b.size << " "
            << (base_room ? "no new base leaf" : "new base leaf " + std::to_string(allocated.front())) << ", "
            << tree_pages << " tree pages added by splits, " << written.size() << " pages written: " << label << '\n';
  return true;
}
// A successor request for a name row the test inserted: the insert's
// metadata advanced by one version under transaction `n`.
db::CatalogVersionRequest NameSuccessor(const db::CatalogInsertRow& inserted, const Uuid& predecessor, u64 n,
                                        const Uuid& version, c::CatalogNamePayload name, bool drop) {
  db::CatalogVersionRequest r;
  r.role = 2;
  r.transaction_order = n;
  r.transaction_uuid = TxId(n);
  r.row_uuid = inserted.row_uuid;
  r.predecessor_version_uuid = predecessor;
  r.version_uuid = version;
  r.metadata = inserted.metadata;
  r.metadata.definition_version += 1;
  r.metadata.creator_transaction_uuid = {UuidKind::transaction, TxId(n)};
  r.metadata.creator_local_transaction_id = n;
  if (drop) {
    r.metadata.record.header.deleted = true;
    r.metadata.lifecycle = c::CatalogObjectLifecycle::dropped;
    r.metadata.status = c::CatalogObjectStatus::retired;
    r.metadata.retired_transaction_uuid = {UuidKind::transaction, TxId(n)};
  }
  r.name = std::move(name);
  // One page identity, should the version need a new base leaf.
  r.new_pages = {{V7(Ms(version), 0xe10000 + version.bytes[15]), V7(Ms(version), 0xe20000 + version.bytes[15])}};
  return r;
}
// A written successor as the base of the next one.
db::CatalogInsertRow AsRow(const db::CatalogVersionRequest& r) {
  return db::CatalogInsertRow{2, r.row_uuid, r.version_uuid, r.metadata, r.name};
}
// ---- Name cascade (N4b) ------------------------------------------------------------------
// Every version of every name entry row: where the cascade checks look.
struct EntryVersion {
  Uuid row, version;
  u64 row_version = 0, order = 0;
  bool deleted = false;
  c::CatalogNameEntry entry;
};
std::vector<EntryVersion> EntryVersionsOf(const Db& b, std::span<const byte> file) {
  RoleScope scope(b, 2);
  const auto rel = ReadRelation(b, file);
  std::vector<EntryVersion> out;
  for (const auto& l : rel.leaves)
    for (const auto& row : l.leaf.body.rows) {
      const auto& m = l.metadata.at(row.version_uuid);
      const c::CatalogNameVersionBinding at{
          {UuidKind::database, l.leaf.header.database_uuid}, {UuidKind::filespace, l.leaf.header.filespace_uuid},
          row.row_uuid, {UuidKind::row, row.version_uuid}, m.record.header.object_uuid, row.transaction_uuid, l.page,
          row.stable_slot_id, row.storage_generation, row.row_version, row.local_transaction_id, m.catalog_generation};
      const std::vector<byte> bytes(reinterpret_cast<const byte*>(m.record.payload.data()),
                                    reinterpret_cast<const byte*>(m.record.payload.data()) + m.record.payload.size());
      const auto decoded = c::DecodeCatalogNameEnvelope(bytes, at);
      Check(decoded.ok(), "every stored name decodes against where it is");
      if (const auto* e = std::get_if<c::CatalogNameEntry>(&decoded.record->payload))
        out.push_back({row.row_uuid.value, row.version_uuid, row.row_version, row.local_transaction_id,
                       m.record.header.deleted, *e});
    }
  return out;
}
// Each entry row's newest version, the versions of transactions in `dead` left out.
std::map<Uuid, EntryVersion> NewestEntries(const Db& b, std::span<const byte> file, const std::set<u64>& dead = {}) {
  std::map<Uuid, EntryVersion> out;
  for (auto& v : EntryVersionsOf(b, file)) {
    if (dead.contains(v.order)) continue;
    const auto at = out.find(v.row);
    if (at == out.end() || at->second.row_version < v.row_version) out.insert_or_assign(v.row, std::move(v));
  }
  return out;
}
// SB_NATIVE_NAME_ROW_V4: InsertRefused with page identities and a growing
// binding, so the names relation's room (smaller rows pack the create's leaves
// differently) does not decide a collision case. (Was: InsertRefused, whose
// binding cannot grow; the leaves had room by chance of version 3's row sizes.)
void RefusedGrowing(const Db& b, Session& s, const std::string& path, db::CatalogInsertRequest r, CE error,
                    std::string_view label) {
  const auto before = ReadAll(path);
  r.new_pages = PageIds(9);
  const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), r);
  if (result.error != error) std::cerr << label << ": got " << db::CatalogVersionWriteErrorName(result.error) << '\n';
  Check(result.error == error && result.writes == 0 && result.syncs == 0 && !result.attempted && result.allocated_pages.empty(),
        std::string(label) + ": refused as expected with no write");
  Check(ReadAll(path) == before, std::string(label) + ": the file is unchanged");
}
// SB_NATIVE_NAME_ROW_V4 (owner Q157 = 1): the names a path walks, as stored:
// the newest version of every name row (versions of `dead` transactions left
// out), not deleted, indexed by the path rule's index. The payloads live in
// `keep` for the index's life.
struct NewestNameIndex {
  std::deque<c::CatalogNamePayload> keep;
  c::CatalogNameIndex index;
};
std::unique_ptr<NewestNameIndex> NewestNames(const Db& b, std::span<const byte> file, const std::set<u64>& dead = {}) {
  RoleScope scope(b, 2);
  const auto rel = ReadRelation(b, file);
  struct Version { u64 row_version = 0; bool deleted = false; c::CatalogNamePayload payload; };
  std::map<Uuid, Version> newest;
  for (const auto& l : rel.leaves)
    for (const auto& row : l.leaf.body.rows) {
      if (dead.contains(row.local_transaction_id)) continue;
      const auto& m = l.metadata.at(row.version_uuid);
      const c::CatalogNameVersionBinding at{
          {UuidKind::database, l.leaf.header.database_uuid}, {UuidKind::filespace, l.leaf.header.filespace_uuid},
          row.row_uuid, {UuidKind::row, row.version_uuid}, m.record.header.object_uuid, row.transaction_uuid, l.page,
          row.stable_slot_id, row.storage_generation, row.row_version, row.local_transaction_id, m.catalog_generation};
      const std::vector<byte> bytes(reinterpret_cast<const byte*>(m.record.payload.data()),
                                    reinterpret_cast<const byte*>(m.record.payload.data()) + m.record.payload.size());
      const auto decoded = c::DecodeCatalogNameEnvelope(bytes, at);
      Check(decoded.ok(), "every stored name decodes against where it is");
      auto& v = newest[row.row_uuid.value];
      if (v.row_version <= row.row_version) v = {row.row_version, m.record.header.deleted, decoded.record->payload};
    }
  auto out = std::make_unique<NewestNameIndex>();
  for (const auto& [row, v] : newest)
    if (!v.deleted) out->index.Add(c::BorrowCatalogNamePayload(out->keep.emplace_back(v.payload)));
  return out;
}
// Whether `e`'s path (walked over `names`) runs through `scope_object` above
// the entry itself.
bool RunsThrough(const c::CatalogNameEntry& e, const NewestNameIndex& names, const Uuid& scope_object) {
  const auto path = c::ResolveCatalogNamePath(c::BorrowCatalogNameEntry(e), names.index);
  if (!path.ok() || e.object_uuid.value == scope_object) return false;
  for (std::size_t i = 0; i + 1 < path.components.size(); ++i)
    if (path.components[i].entry.object_uuid.value == scope_object) return true;
  return false;
}
// SB_NATIVE_NAME_CASCADE (N4b), since SB_NATIVE_NAME_ROW_V4 (owner Q157 = 1,
// Q158 = 1, 2026-11-14): renaming a scope's name (the template's schema, whose
// name is a component of every path below it) writes that row's successor and
// nothing else; every entry below keeps its version and renders the new name
// by the walk. Written out here: the entries below are those whose walked path
// runs through the schema; after the rename each one's newest version is the
// one it had, and its walked path holds the renamed entry at the schema's
// place; the renamed version's UUID-to-name cell carries its entry UUID only.
// Also: another transaction's entry below the scope in progress, which no
// longer conflicts with the rename (owner Q212, 2026-11-15: its path walks
// through either name; was a conflict, Q47 = 1), a drop that would leave the
// entries below without a path (refused, kept), and failing each write of the
// rename in turn.
// (Was: the rename regenerated every entry below in the same write - its
// stored full path the scope's new path then the rest of its old one, its
// UUID-to-name display components changed at the scope's place - from
// caller-issued cascade identities; one identity short was
// cascade_versions_exhausted with the count needed.)
void NameCascade(const Db& b, const NameTemplate& t, u16 role, std::size_t definitions) {
  const auto path = b.Copy(b.bytes, "cascade.db");
  Session s(b, path);
  const auto schema = t.entry.scope_uuid.value;
  // The schema's name in the template's language, and its row.
  // `dead`: transactions that rolled back, whose versions are not the base.
  const auto scope_entry = [&](std::span<const byte> file, const std::set<u64>& dead = {}) {
    for (const auto& [row, v] : NewestEntries(b, file, dead))
      if (!v.deleted && v.entry.object_uuid.value == schema && v.entry.language_uuid.value == t.entry.language_uuid.value &&
          v.entry.default_for_language)
        return v;
    Check(false, "the template's scope has a name in the template's language");
    return EntryVersion{};
  };
  const auto as_row = [&](std::span<const byte> file, const EntryVersion& v) {
    RoleScope a(b, 2);
    const auto rel = ReadRelation(b, file);
    for (const auto& l : rel.leaves)
      for (const auto& row : l.leaf.body.rows)
        if (row.version_uuid == v.version) {
          db::CatalogInsertRow r{2, row.row_uuid.value, row.version_uuid, l.metadata.at(row.version_uuid), c::CatalogNamePayload{v.entry}};
          r.metadata.record.payload.clear();
          return r;
        }
    Check(false, "the scope's name row is found");
    return db::CatalogInsertRow{};
  };
  const auto below = [&](std::span<const byte> file) {
    const auto names = NewestNames(b, file);
    std::vector<EntryVersion> out;
    for (const auto& [row, v] : NewestEntries(b, file))
      if (!v.deleted && v.entry.lifecycle_state == c::CatalogNameLifecycle::active && RunsThrough(v.entry, *names, schema))
        out.push_back(v);
    return out;
  };
  const auto rename_request = [&](std::span<const byte> file, u64 n, unsigned k, const std::set<u64>& dead = {},
                                  const std::string& text = "orders_cascaded") {
    const auto old = scope_entry(file, dead);
    Check(old.entry.identifier_profile_uuid.value == t.entry.identifier_profile_uuid.value,
          "the scope's name keys under the template's identifier profile");
    auto e = Keyed(old.entry, t, text);
    auto r = NameSuccessor(as_row(file, old), old.version, n, VersionId(k), c::CatalogNamePayload{e}, false);
    // (Was: also caller-issued cascade identities, r.cascade_versions.)
    for (unsigned i = 0; i < 16; ++i)
      r.new_pages.push_back({V7(kT + 1100000 + 20 * k + i, 0xf50000 + k), V7(kT + 1100000 + 20 * k + i, 0xf60000 + k)});
    return std::pair{r, e};
  };

  // Another transaction's entry below the scope, in progress: owner Q212
  // (2026-11-15, SB_NATIVE_NAME_PATH_CONFLICT_BREAK): the rename leaves its
  // path walking (through the new name if 3 commits, the old one if not), so
  // it does not conflict; both commit and the database verifies. (Was, Q47 = 1:
  // write_conflict with 2, no write; before that "cannot cascade it". The
  // main rename below was then transaction 3's; it is now 4's, the drop 5's,
  // and the failed-write copies' 5 and 6.)
  Begin(s, 2);
  {
    const auto file = ReadAll(path);
    const auto named = NamedAfter(b, file, t, role, After(b, file, role), 3101, 2, "w3b_below_scope");
    ExpectInsert(b, s, path, Request(2, named.Rows()), "a named object below the scope, in progress");
  }
  Begin(s, 3);
  {
    const auto file = ReadAll(path);
    auto [r, e] = rename_request(file, 3, 9100, {}, "orders_q212");
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), r);
    if (!result.ok()) std::cerr << "Q212 rename over an entry below: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "Q212: renaming the scope over another transaction's entry below it succeeds "
                       "(was: write_conflict with it, Q47)");
  }
  Commit(*s.w, s.sink(), 2);
  Commit(*s.w, s.sink(), 3);
  ExpectNamedVerification(b, path, definitions + 1, "Q212: an entry below and the scope's rename, both committed", false, true);
  Begin(s, 4);

  auto pre = ReadAll(path);
  const auto old_scope = scope_entry(pre);
  const auto expected = below(pre);
  Check(!expected.empty(), "entries below the scope");
  // The rename, checked against the rule above: one new entry version (the
  // scope's), every entry below unchanged and rendered through the new name.
  const auto check_rename = [&](std::span<const byte> before, std::span<const byte> after,
                                const db::CatalogVersionWriteResult& result, const c::CatalogNameEntry& renamed,
                                const std::string& label) {
    std::set<Uuid> had;
    for (const auto& v : EntryVersionsOf(b, before)) had.insert(v.version);
    std::vector<EntryVersion> added;
    for (const auto& v : EntryVersionsOf(b, after))
      if (!had.contains(v.version)) added.push_back(v);
    Check(added.size() == 1 && added[0].row == old_scope.row && added[0].entry.raw_name_text == renamed.raw_name_text,
          label + ": exactly one new entry version, the scope's own successor");
    const auto newest = NewestEntries(b, after);
    const auto names = NewestNames(b, after);
    for (const auto& old : expected) {
      const auto now = newest.find(old.row);
      Check(now != newest.end() && now->second.version == old.version, label + ": an entry below keeps its version");
      const auto walked = c::ResolveCatalogNamePath(c::BorrowCatalogNameEntry(old.entry), names->index);
      bool through = false;
      for (const auto& component : walked.components)
        through = through || (component.entry.name_entry_uuid.value == renamed.name_entry_uuid.value &&
                              component.entry.raw_name_text == renamed.raw_name_text);
      Check(walked.ok() && through, label + ": an entry below renders the scope's new name by the walk");
    }
    const auto t2 = ReadTreeAt(b, after, NameRootPage(b, after, 23));
    bool cell = false;
    for (const auto leaf : t2.leaves)
      for (const auto& x : t2.pages[leaf].page.cells)
        if (x.key.version_uuid == added[0].version) {
          const auto payload = c::DecodeCatalogNameUuidTreeEntryPayload(x.payload);
          Check(payload && *payload == renamed.name_entry_uuid.value,
                label + ": the renamed version's UUID-to-name cell carries its entry UUID only");
          cell = true;
        }
    Check(cell, label + ": the renamed version has its UUID-to-name cell");
    (void)result;
  };
  const auto written_pre = pre;
  {
    // Q212: transaction 4 (was 3, version 9100).
    auto [r, e] = rename_request(pre, 4, 9150);
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), r);
    if (!result.ok()) std::cerr << "rename: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "renaming the scope writes its own row");
    const auto after = ReadAll(path);
    check_rename(pre, after, result, e, "the rename");
    std::cout << b.name << " scope rename page_size=" << b.size << ": " << expected.size() << " entries below the scope, "
              << result.writes << " writes, " << result.allocated_pages.size() << " new pages\n";
    Commit(*s.w, s.sink(), 4);
    ExpectNamedVerification(b, path, definitions + 1, "a scope rename, committed", false, true);
    // Dropping the scope's only name: refused. SB_NATIVE_NAME_LAST_NAME (owner
    // Q227, 2026-11-15): it is the schema's last name, so object_last_name,
    // checked before the paths below it. (Was: invalid_successor, because it
    // would leave the entries below without a path; that check is kept for a
    // change that leaves the object other names.) Q212: transaction 5 (was 4).
    Begin(s, 5);
    const auto now = ReadAll(path);
    const auto renamed_scope = scope_entry(now);
    auto dropped = renamed_scope.entry;
    dropped.lifecycle_state = c::CatalogNameLifecycle::dropped;
    dropped.dropped_transaction_uuid = {UuidKind::transaction, TxId(5)};
    auto drop = NameSuccessor(as_row(now, renamed_scope), renamed_scope.version, 5, VersionId(9900), c::CatalogNamePayload{dropped}, true);
    Refused(b, s, path, drop, CE::object_last_name, "dropping the scope's only name (Q227; was invalid_successor: paths below need it)");
    Rollback(*s.w, s.sink(), 5);
  }
  // SB_CATALOG_SPLIT_LAG / careful write: the rename again on copies of the
  // file before it, by a fresh transaction, failing each of its writes in
  // turn. Every time the database verifies (the failed transaction's versions
  // and stamps are a dead transaction's); the rename then succeeds by another
  // transaction, writing its own row only, and verifies.
  // Q212: transactions 5 and 6 (was 4 and 5): the copies are of the file with
  // transaction 4 begun.
  unsigned failures = 0;
  for (u32 w = 1; w <= 256; ++w) {
    const auto copy = b.Copy(written_pre, "cascade-crash.db");
    Session c(b, copy);  // restart: transaction 4 was in progress, now dead
    Begin(c, 5);
    auto [r, e] = rename_request(written_pre, 5, 9200);
    KindFaultSink sink(c.sink(), KindFaultSink::Kind::write, w);
    const auto result = db::WriteCatalogSuccessorVersion(sink, GrowingBinding(b), r);
    if (result.ok()) {
      fs::remove(copy);
      break;
    }
    ++failures;
    Check(result.error == CE::write_failed, "a failed write is write_failed");
    Rollback(*c.w, c.sink(), 5);
    if (w <= 3 || w % 8 == 0) ExpectNamedVerification(b, copy, definitions + 1, "after a failed rename write " + std::to_string(w), false, true);
    Begin(c, 6);
    const auto file = ReadAll(copy);
    auto [next, ne] = rename_request(file, 6, 9600, {5});
    const auto done = db::WriteCatalogSuccessorVersion(c.sink(), GrowingBinding(b), next);
    if (!done.ok()) std::cerr << "after failed rename write " << w << ": " << db::CatalogVersionWriteErrorName(done.error) << '\n';
    Check(done.ok(), "the rename succeeds after failed rename write " + std::to_string(w));
    check_rename(file, ReadAll(copy), done, ne, "the rename after failed write " + std::to_string(w));
    Commit(*c.w, c.sink(), 6);
    if (w <= 3 || w % 8 == 0) ExpectNamedVerification(b, copy, definitions + 1, "the rename after failed write " + std::to_string(w), false, true);
    fs::remove(copy);
  }
  Check(failures > 0, "the rename has failure points");
  std::cout << b.name << " scope rename crashes page_size=" << b.size << " failure points " << failures << '\n';
  fs::remove(path);
}


// The newest version of the name row whose payload `match` accepts, as a
// request row (payload cleared, the name alongside).
template <class Match>
db::CatalogInsertRow NameRowOf(const Db& b, std::span<const byte> file, Match match, const std::string& what) {
  RoleScope scope(b, 2);
  const auto rel = ReadRelation(b, file);
  std::optional<db::CatalogInsertRow> out;
  u64 newest = 0;
  for (const auto& l : rel.leaves)
    for (const auto& row : l.leaf.body.rows) {
      const auto& m = l.metadata.at(row.version_uuid);
      const c::CatalogNameVersionBinding at{
          {UuidKind::database, l.leaf.header.database_uuid}, {UuidKind::filespace, l.leaf.header.filespace_uuid},
          row.row_uuid, {UuidKind::row, row.version_uuid}, m.record.header.object_uuid, row.transaction_uuid, l.page,
          row.stable_slot_id, row.storage_generation, row.row_version, row.local_transaction_id, m.catalog_generation};
      const std::vector<byte> bytes(reinterpret_cast<const byte*>(m.record.payload.data()),
                                    reinterpret_cast<const byte*>(m.record.payload.data()) + m.record.payload.size());
      const auto decoded = c::DecodeCatalogNameEnvelope(bytes, at);
      Check(decoded.ok(), "every stored name decodes against where it is");
      if (!match(decoded.record->payload) || (out && row.row_version < newest)) continue;
      newest = row.row_version;
      out = db::CatalogInsertRow{2, row.row_uuid.value, row.version_uuid, m, decoded.record->payload};
      out->metadata.record.payload.clear();
    }
  Check(out.has_value(), what + " is found");
  return *out;
}
// The version of the name row whose payload `match` accepts that
// transaction `n` sees: its own newest, else the committed one (rolled-back
// versions passed over), as a request row. (NameRowOf takes the newest
// version, whoever wrote it.)
template <class Match>
db::CatalogInsertRow NameRowSeen(const Db& b, const std::string& path, u64 n, Match match, const std::string& what) {
  const auto file = ReadAll(path);
  const auto any = NameRowOf(b, file, match, what);
  RoleScope scope(b, 2);
  const auto rel = ReadRelation(b, file);
  std::optional<Uuid> version;
  for (const auto& v : rel.Versions(any.row_uuid))
    if (!version && rel.At(v.first).leaf.body.rows[v.second].local_transaction_id == n)
      version = rel.At(v.first).leaf.body.rows[v.second].version_uuid;
  if (!version) {
    const auto seen = Peek(b, path, any.row_uuid);
    Check(seen.read && seen.version.has_value(), what + ": a version is seen");
    version = seen.version;
  }
  std::optional<db::CatalogInsertRow> out;
  {
    for (const auto& l : rel.leaves)
      for (const auto& row : l.leaf.body.rows) {
        if (row.version_uuid != *version) continue;
        const auto& m = l.metadata.at(row.version_uuid);
        const c::CatalogNameVersionBinding at{
            {UuidKind::database, l.leaf.header.database_uuid}, {UuidKind::filespace, l.leaf.header.filespace_uuid},
            row.row_uuid, {UuidKind::row, row.version_uuid}, m.record.header.object_uuid, row.transaction_uuid, l.page,
            row.stable_slot_id, row.storage_generation, row.row_version, row.local_transaction_id, m.catalog_generation};
        const std::vector<byte> bytes(reinterpret_cast<const byte*>(m.record.payload.data()),
                                      reinterpret_cast<const byte*>(m.record.payload.data()) + m.record.payload.size());
        const auto decoded = c::DecodeCatalogNameEnvelope(bytes, at);
        Check(decoded.ok(), "the seen name version decodes");
        out = db::CatalogInsertRow{2, row.row_uuid.value, row.version_uuid, m, decoded.record->payload};
        out->metadata.record.payload.clear();
      }
  }
  Check(out.has_value(), what + ": the seen version is read");
  return *out;
}
// A further entry for the object `of` names (by `n`, at row `key`): `text`
// in `language`, as `name_class`, default for its language or not, named in
// the same scope.
// A second language for a test: fr-CA, or de-DE when the template is fr-CA
// (language constants, SB_CATALOG_LANGUAGE_CONSTANTS; was "fr"/"de" text).
Uuid OtherLanguage(const Uuid& template_language) {
  return template_language == c::kCatalogLanguage_fr_CA ? c::kCatalogLanguage_de_DE : c::kCatalogLanguage_fr_CA;
}
db::CatalogInsertRow EntryLike(const db::CatalogInsertRow& of, const NameTemplate& t, const Uuid& key, unsigned k, u64 n,
                               const std::string& text, const Uuid& language, bool default_for_language,
                               c::CatalogNameClass name_class) {
  auto row = of;
  row.row_uuid = key;
  row.version_uuid = V7(Ms(key), 0x740000 + k);
  const scratchbird::core::platform::TypedUuid id{UuidKind::object, V7(Ms(key), 0x750000 + k)};
  row.metadata.record.header.object_uuid = id;
  row.metadata.record.header.row_uuid = {UuidKind::row, key};
  /* SB_CATALOG_NO_NAME_REFERENCE (owner Q248 = 1): no default_name_uuid */
  row.metadata.creator_transaction_uuid = {UuidKind::transaction, TxId(n)};
  row.metadata.creator_local_transaction_id = n;
  row.metadata.definition_version = 1;
  const auto& base = std::get<c::CatalogNameEntry>(*of.name);
  auto e = Keyed(base, t, text);
  e.name_entry_uuid = id;
  e.language_uuid = c::CatalogLanguageIdentity(language);
  e.name_class = name_class;
  e.default_for_object = false;
  e.default_for_language = default_for_language;
  e.created_transaction_uuid = row.metadata.creator_transaction_uuid;
  e.catalog_generation_id = row.metadata.catalog_generation;
  row.name = c::CatalogNamePayload{e};
  Check(c::CatalogNamePayloadMatchesMetadata(*row.name, row.metadata), "the further entry agrees with its metadata");
  return row;
}
// SB_NATIVE_NAME_CASCADE (N4b): the path rule's choices, each moved by a
// change to the schema's names and checked against expectations written out
// here (not computed by the shared path rule):
//  - an entry in a language the schema has no name in (French) runs through
//    the schema's vector default;
//  - the schema's default name changed to an alias (four rows by one
//    transaction: the old entry unmarked, which moves nothing while it is the
//    vector's default; the alias marked default, which moves every English
//    entry below; the vector's default, which moves the French one; the
//    definition's default name);
//  - the old English entry, which no path now uses, dropped: nothing moves.
// Each transaction is committed and the database verifies.
// SB_NATIVE_NAME_ROW_V4 (owner Q157 = 1, Q158 = 1): every step writes only
// its own row; "moves" is now what the walk renders: the entries below keep
// their versions and their walked paths run through the new name. (Was: each
// moved entry got a cascaded version whose stored full path and UUID-to-name
// display components ran through the new name, in row-UUID order.)
void NameCascadePaths(const Db& b, const NameTemplate& t, u16 role, std::size_t definitions) {
  const auto path = b.Copy(b.bytes, "cascade-paths.db");
  Session s(b, path);
  const auto schema = t.entry.scope_uuid.value;
  const auto entry_of = [&](std::span<const byte> file, const Uuid& language, bool default_only) {
    return NameRowOf(b, file, [&](const c::CatalogNamePayload& p) {
      const auto* e = std::get_if<c::CatalogNameEntry>(&p);
      return e && e->object_uuid.value == schema && e->language_uuid.value == language && (!default_only || e->default_for_language);
    }, "the schema's entry in the language");
  };
  const auto english = std::get<c::CatalogNameEntry>(*entry_of(b.bytes, t.entry.language_uuid.value, true).name);
  const Uuid other_language = OtherLanguage(t.entry.language_uuid.value);
  // A named object below the schema, then its name in the other language.
  Begin(s, 2);
  auto file = ReadAll(path);
  const auto named = NamedAfter(b, file, t, role, After(b, file, role), 3201, 2, "w3b_paths_object");
  ExpectInsert(b, s, path, Request(2, named.Rows()), "a named object below the schema");
  file = ReadAll(path);
  const auto foreign = EntryLike(named.entry, t, V7(After(b, file, role), 0xd10001), 1, 2, "w3b_paths_objet", other_language, true,
                                 c::CatalogNameClass::primary);
  // 3c: the larger names relation (agent config objects, longer agent names)
  // can leave this leaf full at 16 KiB; then the insert takes new pages.
  ExpectInsertOrGrow(b, s, path, Request(2, {foreign}), "its name in another language, through the schema's vector default", 6);
  // An English alias of the schema, not its English default.
  file = ReadAll(path);
  // Owner Q247: ADD NAME writes the schema's definition row first.
  Touch(b, s.sink(), path, schema, 2, 9602, "an alias of the schema");
  file = ReadAll(path);
  const auto alias = EntryLike(entry_of(file, t.entry.language_uuid.value, true), t, V7(After(b, file, role), 0xd10002), 2, 2,
                               "w3b_paths_alias", t.entry.language_uuid.value, false, c::CatalogNameClass::alias);
  ExpectInsertOrGrow(b, s, path, Request(2, {alias}), "an alias of the schema", 2);
  Commit(*s.w, s.sink(), 2);
  ExpectNamedVerification(b, path, definitions + 1, "the further names, committed", false, true);
  const auto alias_entry = std::get<c::CatalogNameEntry>(*alias.name);
  // The expected moves, written out: entries below the schema in `language`
  // (or not in it), whose path's schema part `from` becomes `to`.
  const auto expect_moves = [&](std::span<const byte> before, std::span<const byte> after, const db::CatalogVersionWriteResult& result,
                                const c::CatalogNameEntry& from, const c::CatalogNameEntry& to, bool english_only,
                                const std::string& label) {
    (void)result;
    const auto was = NewestNames(b, before);
    const auto now = NewestNames(b, after);
    const auto through = [](const NewestNameIndex& names, const c::CatalogNameEntry& e, const Uuid& entry) {
      const auto walked = c::ResolveCatalogNamePath(c::BorrowCatalogNameEntry(e), names.index);
      if (!walked.ok()) return false;
      for (std::size_t i = 0; i + 1 < walked.components.size(); ++i)
        if (walked.components[i].entry.name_entry_uuid.value == entry) return true;
      return false;
    };
    std::vector<EntryVersion> want;
    for (const auto& [row, v] : NewestEntries(b, before))
      if (!v.deleted && v.entry.lifecycle_state == c::CatalogNameLifecycle::active &&
          through(*was, v.entry, from.name_entry_uuid.value) &&
          (v.entry.language_uuid.value == t.entry.language_uuid.value) == english_only)
        want.push_back(v);
    Check(!want.empty(), label + ": entries ran through the old name");
    const auto newest = NewestEntries(b, after);
    for (const auto& v : want) {
      Check(newest.at(v.row).version == v.version, label + ": an entry below keeps its version (nothing cascaded)");
      Check(through(*now, v.entry, to.name_entry_uuid.value), label + ": its walked path runs through the new name");
    }
  };
  // The schema's default name becomes the alias: ONE request writing two
  // entry rows (SB_NATIVE_NAME_DEFAULT_SWITCH, owner Q228 revisited,
  // 2026-11-16: "A default switch updates TWO entry rows"; the flags live on
  // the entries): the English entry's default_for_language and
  // default_for_object cleared, the alias's set, after the schema's
  // definition row is written (Q247). Every English entry below, and the
  // entry in the other language (which falls back to the object default),
  // now walk through the alias. (Was: four rows - the two entries' flags in
  // two requests, the vector's default and the definition's default_name_uuid.)
  Begin(s, 3);
  {
    Touch(b, s.sink(), path, schema, 3, 9300, "the default switch");
    file = ReadAll(path);
    const auto old_row = entry_of(file, t.entry.language_uuid.value, true);
    auto old_entry = std::get<c::CatalogNameEntry>(*old_row.name);
    old_entry.default_for_language = false;
    old_entry.default_for_object = false;
    auto r = NameSuccessor(old_row, old_row.version_uuid, 3, VersionId(9301), c::CatalogNamePayload{old_entry}, false);
    const auto alias_row = NameRowOf(b, file, [&](const c::CatalogNamePayload& p) {
      const auto* e = std::get_if<c::CatalogNameEntry>(&p);
      return e && e->name_entry_uuid.value == alias_entry.name_entry_uuid.value;
    }, "the alias");
    auto new_entry = std::get<c::CatalogNameEntry>(*alias_row.name);
    new_entry.default_for_language = true;
    new_entry.default_for_object = true;
    const auto pair = NameSuccessor(alias_row, alias_row.version_uuid, 3, VersionId(9302), c::CatalogNamePayload{new_entry}, false);
    r.paired = db::CatalogVersionRequest::PairedName{pair.row_uuid, pair.predecessor_version_uuid, pair.version_uuid, pair.metadata,
                                                      *pair.name};
    for (unsigned i = 0; i < 16; ++i)
      r.new_pages.push_back({V7(kT + 1600000 + i, 0xf70000 + i), V7(kT + 1600000 + i, 0xf80000 + i)});
    // Each half alone is refused before any write: the clear leaves the
    // object without a default (default_name_in_use), the set doubles it
    // (duplicate_default_name).
    {
      auto clear_only = r;
      clear_only.paired.reset();
      Refused(b, s, path, clear_only, CE::default_name_in_use, "clearing the object default alone");
      auto set_only = pair;
      for (unsigned i = 0; i < 16; ++i)
        set_only.new_pages.push_back({V7(kT + 1610000 + i, 0xf70000 + i), V7(kT + 1610000 + i, 0xf80000 + i)});
      Refused(b, s, path, set_only, CE::duplicate_default_name, "setting a second object default alone");
    }
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), r);
    if (!result.ok()) std::cerr << "the default switch: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "the schema's default switched: two entry rows in one write");
    const auto after = ReadAll(path);
    expect_moves(file, after, result, english, alias_entry, true, "the alias default for English");
    expect_moves(file, after, result, english, alias_entry, false, "the alias the object default");
    Commit(*s.w, s.sink(), 3);
    ExpectNamedVerification(b, path, definitions + 1, "the schema's default name switched, committed", false, true);
  }
  // The old English entry, now on no path, dropped: nothing moves.
  Begin(s, 4);
  {
    Touch(b, s.sink(), path, schema, 4, 9319, "the unused name's drop");
    file = ReadAll(path);
    const auto row = NameRowOf(b, file, [&](const c::CatalogNamePayload& p) {
      const auto* e = std::get_if<c::CatalogNameEntry>(&p);
      return e && e->name_entry_uuid.value == english.name_entry_uuid.value;
    }, "the old English entry");
    auto e = std::get<c::CatalogNameEntry>(*row.name);
    e.lifecycle_state = c::CatalogNameLifecycle::dropped;
    e.dropped_transaction_uuid = {UuidKind::transaction, TxId(4)};
    auto r = NameSuccessor(row, row.version_uuid, 4, VersionId(9320), c::CatalogNamePayload{e}, true);
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), r);
    if (!result.ok()) std::cerr << "drop: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "dropping a name no path uses moves nothing (was: and result.cascaded empty)");
    Commit(*s.w, s.sink(), 4);
    ExpectNamedVerification(b, path, definitions + 1, "the unused name dropped, committed", false, true);
  }
  std::cout << b.name << " name cascade paths page_size=" << b.size << ": default name switched (two entry rows in one request; was 4 rows), unused drop\n";
  fs::remove(path);
}

// ---- Paths through another transaction's change (owner Q47 = 1) ----------------------------
// The template's schema's name in the template's language (its newest version,
// those of `dead` transactions left out), as a request row.
EntryVersion ScopeEntry(const Db& b, const NameTemplate& t, std::span<const byte> file, const std::set<u64>& dead = {}) {
  for (const auto& [row, v] : NewestEntries(b, file, dead))
    if (!v.deleted && v.entry.object_uuid.value == t.entry.scope_uuid.value && v.entry.language_uuid.value == t.entry.language_uuid.value &&
        v.entry.default_for_language)
      return v;
  Check(false, "the template's scope has a name in the template's language");
  return EntryVersion{};
}
// A rename of the template's schema by `n` (version VersionId(k)), with
// `identities` cascade identities of its own range and page identities.
db::CatalogVersionRequest ScopeRename(const Db& b, const NameTemplate& t, std::span<const byte> file, u64 n, unsigned k,
                                      std::size_t identities, const std::string& text, const std::set<u64>& dead = {}) {
  const auto old = ScopeEntry(b, t, file, dead);
  const auto row = NameRowOf(b, file, [&](const c::CatalogNamePayload& p) {
    const auto* e = std::get_if<c::CatalogNameEntry>(&p);
    return e && e->name_entry_uuid.value == old.entry.name_entry_uuid.value;
  }, "the scope's name row");
  auto e = Keyed(old.entry, t, text);
  auto r = NameSuccessor(row, old.version, n, VersionId(k), c::CatalogNamePayload{e}, false);
  (void)identities;  // (Was: that many caller-issued cascade identities; SB_NATIVE_NAME_ROW_V4.)
  for (unsigned i = 0; i < 16; ++i)
    r.new_pages.push_back({V7(kT + 1800000 + 20 * u64{k} + i, 0xf90000 + k), V7(kT + 1800000 + 20 * u64{k} + i, 0xfa0000 + k)});
  return r;
}
// The live entries whose walked path runs through `scope_object`
// (SB_NATIVE_NAME_ROW_V4; was: whose stored full path had a prefix).
std::size_t EntriesBelow(const Db& b, std::span<const byte> file, const Uuid& scope_object, const std::set<u64>& dead = {}) {
  std::size_t n = 0;
  const auto names = NewestNames(b, file, dead);
  for (const auto& [row, v] : NewestEntries(b, file, dead))
    if (!v.deleted && v.entry.lifecycle_state == c::CatalogNameLifecycle::active && RunsThrough(v.entry, *names, scope_object)) ++n;
  return n;
}
// Startup verification of a file, as one line: the full verification's
// first refusing verifier (the names binding verifier runs first, then the
// paths verifier among the others), or "ok"; "refused_capture" when the
// startup capture refuses the file.
std::string VerificationOutcome(const Db& b, const std::string& path) {
  auto v = Verify(b, path, true);
  if (v.refused) v = Verify(b, path, false, 2);
  std::ostringstream out;
  if (v.full.ok()) {
    out << "ok";
  } else {
    out << "names=" << int(v.full.names.error) << " paths=" << int(v.full.paths.error)
        << " name_trees=" << int(v.full.name_trees.error) << " collisions=" << int(v.full.collisions.error);
  }
  return out.str();
}
// Case E's endings, SB_NATIVE_NAME_LAST_NAME (owner Q227, 2026-11-15: "you
// can not delete the last name but you can drop the sqlobject itself, which
// removes the last name"): the drop of X's only name is refused by the writer,
// object_last_name, with nothing written, so X keeps its name in every
// ending; the database verifies with X and, when the name under X committed,
// with it too. (Was, Q226 observed 2026-11-15 and pinned pending this
// ruling: the writer accepted the drop, and every ending in which it
// committed was refused by startup verification at the name-binding verifier,
// missing_default_name; only "drop first, first rolls back" verified.)
void ExpectEOutcome(const Db& b, const std::string& path, const std::string& label, bool child_committed,
                    std::size_t definitions) {
  ExpectNamedVerification(b, path, definitions + (child_committed ? 2 : 1),
                          label + (child_committed ? ": X and the name under it" : ": X keeps its name"), false, true);
}
// SB_NATIVE_NAME_PATH_CONFLICT (owner Q47 = 1), relaxed by
// SB_NATIVE_NAME_PATH_CONFLICT_BREAK (owner Q212, 2026-11-15), then removed by
// SB_NATIVE_NAME_CONFLICT_WRITE_WRITE_ONLY (owner Q226, 2026-11-15): names
// conflict only write-write on the same name row or by name-key uniqueness in
// a scope; a path is checked in the writing transaction's own view only.
// (Was, Q212: an entry and another transaction's name change, both in
// progress, conflicted when the entry's path walked in one ending of the
// change and not in the other.) Cases:
//  A. the schema renamed by 2, in progress; 3 inserts a named object below it:
//     it succeeds (Q212, kept by Q226). 2 rolls back or commits; 3 commits;
//     the database verifies. (Was, Q47: write_conflict with 2, no write; the
//     insert then succeeded after 2 ended. Before SB_NATIVE_NAME_ROW_V4, after
//     2 committed the insert with its stored path through the old name was
//     invalid_name.)
//  B. 2 inserts a named object below the schema, in progress; 3 renames the
//     schema: it succeeds (Q212, kept by Q226), writing its own row only. 2
//     rolls back; the entries below still walk through the schema. (Was, Q47:
//     write_conflict with 2, the rename succeeding once 2 rolled back; before
//     that "N4b", cascading the entries below but 2's.)
//  C. 2 inserts a named object X, in progress; 3 inserts a name scoped under
//     X: invalid_name (owner Q226: X's name is not in 3's view, so the path
//     does not walk there). (Was, Q212 and Q47: write_conflict with 2, the
//     path walking only if 2 committed; before Q47: invalid_name.) A
//     dependency row X->child under MGA write-write control (owner Q226, not
//     yet in the native catalog) would make this a write_conflict again.
//     2 rolls back: invalid_name (X has no name).
//  D. the schema renamed by 2, in progress; 3 renames a name no path below
//     the schema runs through: it succeeds (before Q47's fix the schema's
//     name left the path index, and everything below it went unnamed), both
//     commit, and the database verifies.
//  E. (Q212, re-targeted by Q226, then Q227) X named and committed, nothing
//     below it; one transaction inserts a name under X, another drops X's only
//     name, in both orders. Owner Q227: the drop is refused object_last_name
//     (X keeps a name; only the drop of X itself removes it), nothing
//     written, in either order; the insert succeeds. (Was, Q226: both writes
//     succeeded, and startup refused the result, missing_default_name; Q212:
//     whichever wrote second got a write_conflict with the first.) The
//     endings: the first rolls back and the second commits, or both commit;
//     each verifies.
void NameConflicts(const Db& b, const NameTemplate& t, u16 role, std::size_t definitions) {
  // A.
  for (const bool commit : {false, true}) {
    const auto path = b.Copy(b.bytes, "conflict-a.db");
    Session s(b, path);
    Begin(s, 2);
    auto file = ReadAll(path);
    const auto rename = ScopeRename(b, t, file, 2, 9400, 4096, "orders_renamed_a");
    const auto renamed = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), rename);
    Check(renamed.ok(), "A: the schema renamed by 2, in progress (was: cascading)");
    Begin(s, 3);
    file = ReadAll(path);
    const auto named = NamedAfter(b, file, t, role, After(b, file, role), 3401, 3, "w3b_conflict_a");
    {
      // Owner Q212: the insert's path walks through the schema's old name and
      // through its new one, so it does not wait on 2. Page identities, as the
      // leaves may be full (SB_NATIVE_NAME_ROW_V4). (Was, Q47: write_conflict
      // with 2, no write, then after 2 rolled back or committed the same rows
      // with page identities succeeded.)
      auto request = Request(3, named.Rows());
      request.new_pages = PageIds(9);
      const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), request);
      if (!result.ok()) std::cerr << "A: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
      Check(result.ok(), "A: an insert below a schema another transaction is renaming succeeds (Q212; was: write "
                         "conflict with it, Q47)");
    }
    if (!commit) {
      Rollback(*s.w, s.sink(), 2);
    } else {
      Commit(*s.w, s.sink(), 2);
    }
    Commit(*s.w, s.sink(), 3);
    ExpectNamedVerification(b, path, definitions + 1, commit ? "A: rename committed, insert below" : "A: rename rolled back, insert below",
                            false, true);
    fs::remove(path);
  }
  // B.
  {
    const auto path = b.Copy(b.bytes, "conflict-b.db");
    Session s(b, path);
    Begin(s, 2);
    auto file = ReadAll(path);
    const auto below = EntriesBelow(b, file, t.entry.scope_uuid.value);
    const auto named = NamedAfter(b, file, t, role, After(b, file, role), 3402, 2, "w3b_conflict_b");
    ExpectInsert(b, s, path, Request(2, named.Rows()), "B: a named object below the schema, in progress");
    Begin(s, 3);
    file = ReadAll(path);
    // Owner Q212: 2's entry walks through the schema's old name and its new
    // one, so the rename does not wait on 2. (Was, Q47: write_conflict with 2,
    // no write; after 2 rolled back the rename, version 9411, succeeded.)
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), ScopeRename(b, t, file, 3, 9410, 4096, "orders_renamed_b"));
    if (!result.ok()) std::cerr << "B: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "B: renaming the schema over another transaction's entry below it succeeds (Q212; was: write "
                       "conflict with it, Q47)");
    Rollback(*s.w, s.sink(), 2);
    // SB_NATIVE_NAME_ROW_V4: the rename writes its own row; the entries below
    // (2's rolled back) keep their versions and walk through the new name.
    // (Was: result.cascaded.size() == below, "the rename cascades the entries
    // below but 2's".)
    Check(below > 0 && EntriesBelow(b, ReadAll(path), t.entry.scope_uuid.value, {2}) == below,
          "B: 2 rolled back, the rename stands and the entries below still walk through the schema");
    Commit(*s.w, s.sink(), 3);
    // Only name rows committed (data, Q50): full verification passes.
    ExpectNamedVerification(b, path, definitions, "B: insert rolled back, rename committed", true, true);
    fs::remove(path);
  }
  // C.
  {
    const auto path = b.Copy(b.bytes, "conflict-c.db");
    Session s(b, path);
    Begin(s, 2);
    auto file = ReadAll(path);
    const auto parent = NamedAfter(b, file, t, role, After(b, file, role), 3403, 2, "w3b_conflict_parent");
    {
      // Through the writer: at 8 KiB the names relation may need a new leaf,
      // which the in-place oracle does not model.
      auto r = Request(2, parent.Rows());
      r.new_pages = PageIds(7);
      const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), r);
      if (!result.ok()) std::cerr << "C: X: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
      Check(result.ok(), "C: a named object X, in progress");
    }
    Begin(s, 3);
    file = ReadAll(path);
    auto child = NamedAfter(b, file, t, role, After(b, file, role), 3404, 3, "w3b_conflict_child");
    const auto& x = std::get<c::CatalogNameEntry>(*parent.entry.name);
    auto e = std::get<c::CatalogNameEntry>(*child.entry.name);
    e.scope_uuid = x.object_uuid;  // (was: and X's stored path with e's own key appended)
    child.entry.name = c::CatalogNamePayload{e};
    child.definition.metadata.record.header.parent_uuid = x.object_uuid;
    {
      // SB_NATIVE_NAME_ROW_V4: page identities, as the leaves may be full
      // (smaller rows pack the create's leaves differently). (Was: none.)
      auto request = Request(3, child.Rows());
      request.new_pages = PageIds(9);
      const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), request);
      // Owner Q226 (SB_NATIVE_NAME_CONFLICT_WRITE_WRITE_ONLY): X's name is not
      // in 3's view: invalid_name. (Was, Q212/Q47: write_conflict with 2.)
      if (result.error != CE::invalid_name) std::cerr << "C: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
      Check(result.error == CE::invalid_name && !result.blocker_order && !result.attempted && ReadAll(path) == file,
            "C: a name under an object another transaction is creating, not in this view: invalid_name, no write "
            "(Q226; was: write_conflict with 2, Q212)");
    }
    Rollback(*s.w, s.sink(), 2);
    RefusedGrowing(b, s, path, Request(3, child.Rows()), CE::invalid_name, "C: X rolled back, the name under it has no path");
    Rollback(*s.w, s.sink(), 3);
    fs::remove(path);
  }
  // D.
  {
    const auto path = b.Copy(b.bytes, "conflict-d.db");
    Session s(b, path);
    Begin(s, 2);
    auto file = ReadAll(path);
    const auto scope = ScopeEntry(b, t, file);
    const auto renamed = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), ScopeRename(b, t, file, 2, 9420, 4096, "orders_renamed_d"));
    Check(renamed.ok(), "D: the schema renamed by 2, in progress");
    Begin(s, 3);
    file = ReadAll(path);
    // A name of another object in the template's language and identifier
    // profile, not the database's, whose path does not run through the schema
    // and through which no path below the schema runs.
    std::optional<EntryVersion> other;
    const auto names_d = NewestNames(b, file);
    for (const auto& [row, v] : NewestEntries(b, file))
      if (!other && !v.deleted && v.entry.lifecycle_state == c::CatalogNameLifecycle::active && v.entry.default_for_language &&
          v.entry.scope_uuid.value != v.entry.object_uuid.value && v.entry.language_uuid.value == t.entry.language_uuid.value &&
          v.entry.identifier_profile_uuid.value == t.entry.identifier_profile_uuid.value &&
          // SB_NATIVE_NAME_ROW_V4: by the walk (was: by stored path prefixes),
          // neither below the schema nor above it, nor the schema itself.
          v.entry.object_uuid.value != scope.entry.object_uuid.value &&
          !RunsThrough(v.entry, *names_d, scope.entry.object_uuid.value) &&
          !RunsThrough(scope.entry, *names_d, v.entry.object_uuid.value) && v.order != 2)
        other = v;
    Check(other.has_value(), "D: a name outside the schema's paths");
    const auto row = NameRowOf(b, file, [&](const c::CatalogNamePayload& p) {
      const auto* e = std::get_if<c::CatalogNameEntry>(&p);
      return e && e->name_entry_uuid.value == other->entry.name_entry_uuid.value;
    }, "the unrelated name's row");
    auto e = Keyed(other->entry, t, "w3b_unrelated_d");
    auto r = NameSuccessor(row, other->version, 3, VersionId(9421), c::CatalogNamePayload{e}, false);
    // (Was: 4096 caller-issued cascade identities, r.cascade_versions.)
    for (unsigned i = 0; i < 16; ++i) r.new_pages.push_back({V7(kT + 1950000 + i, 0xfb0000), V7(kT + 1950000 + i, 0xfc0000)});
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), r);
    if (!result.ok()) std::cerr << "D: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "D: a rename no path below the schema runs through succeeds while the schema's rename is in progress");
    Commit(*s.w, s.sink(), 3);
    Commit(*s.w, s.sink(), 2);
    // Only name rows committed (data, Q50): full verification passes.
    ExpectNamedVerification(b, path, definitions, "D: both renames committed", true, true);
    std::cout << b.name << " name conflicts page_size=" << b.size << ": D renamed " << other->entry.raw_name_text
              << " beside the schema's rename\n";
    fs::remove(path);
  }
  // E. (owner Q212, re-targeted by Q226) a drop of X's only name and an
  // insert under X, both orders, two endings. `drop_first`: transaction 3
  // drops X's name and 4 inserts the name under X; else 3 inserts and 4
  // drops. `both`: both commit; else the first rolls back and the second
  // commits.
  for (const bool drop_first : {false, true})
    for (const bool both : {false, true}) {
      const std::string label = std::string("E (") + (drop_first ? "drop first" : "insert first") + ", " +
                                (both ? "both commit" : "first rolls back") + ")";
      const auto path = b.Copy(b.bytes, "conflict-e.db");
      Session s(b, path);
      Begin(s, 2);
      auto file = ReadAll(path);
      const auto parent = NamedAfter(b, file, t, role, After(b, file, role), 3405, 2, "w3b_conflict_e_parent");
      {
        auto r = Request(2, parent.Rows());
        r.new_pages = PageIds(7);
        const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), r);
        if (!result.ok()) std::cerr << label << ": X: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
        Check(result.ok(), label + ": a named object X");
      }
      Commit(*s.w, s.sink(), 2);
      const u64 inserter = drop_first ? 4 : 3, dropper = drop_first ? 3 : 4;
      // The name under X, by `inserter`, and the drop of X's only name, by `dropper`.
      const auto child_rows = [&](std::span<const byte> f) {
        auto child = NamedAfter(b, f, t, role, After(b, f, role), 3406, inserter, "w3b_conflict_e_child");
        const auto& x = std::get<c::CatalogNameEntry>(*parent.entry.name);
        auto e = std::get<c::CatalogNameEntry>(*child.entry.name);
        e.scope_uuid = x.object_uuid;
        child.entry.name = c::CatalogNamePayload{e};
        child.definition.metadata.record.header.parent_uuid = x.object_uuid;
        auto request = Request(inserter, child.Rows());
        request.new_pages = PageIds(9);
        return request;
      };
      auto dropped = std::get<c::CatalogNameEntry>(*parent.entry.name);
      dropped.lifecycle_state = c::CatalogNameLifecycle::dropped;
      dropped.dropped_transaction_uuid = {UuidKind::transaction, TxId(dropper)};
      const auto drop = NameSuccessor(parent.entry, parent.entry.version_uuid, dropper,
                                      VersionId(9460 + 2 * unsigned{drop_first} + unsigned{both}),
                                      c::CatalogNamePayload{dropped}, true);
      const auto insert_child = [&] {
        return db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), child_rows(ReadAll(path)));
      };
      const auto drop_x = [&] { return db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), drop); };
      // Owner Q227 (SB_NATIVE_NAME_LAST_NAME): the drop of X's only name is
      // refused object_last_name with nothing written; the insert under X
      // succeeds. (Was, Q226: both succeeded; Q212: the second was a
      // write_conflict with the first.)
      const auto expect_drop_refused = [&](const db::CatalogVersionWriteResult& result, const std::vector<byte>& before,
                                           const std::string& which) {
        if (result.error != CE::object_last_name)
          std::cerr << label << ": " << which << ": " << db::CatalogVersionWriteErrorName(result.error) << '\n';
        Check(result.error == CE::object_last_name && !result.attempted && result.writes == 0 && ReadAll(path) == before,
              label + ": " + which + ", the drop of X's only name: object_last_name, nothing written (Q227; was: "
                                     "written, then refused at startup, missing_default_name)");
      };
      Begin(s, 3);
      {
        const auto before = ReadAll(path);
        const auto first = drop_first ? drop_x() : insert_child();
        if (drop_first) {
          expect_drop_refused(first, before, "first");
        } else {
          if (!first.ok()) std::cerr << label << ": first: " << db::CatalogVersionWriteErrorName(first.error) << '\n';
          Check(first.ok(), label + ": the first write (the name under X), in progress");
        }
      }
      Begin(s, 4);
      {
        const auto before = ReadAll(path);
        const auto second = drop_first ? insert_child() : drop_x();
        if (drop_first) {
          if (!second.ok()) std::cerr << label << ": second: " << db::CatalogVersionWriteErrorName(second.error) << '\n';
          Check(second.ok(), label + ": the second write (the name under X) succeeds");
        } else {
          expect_drop_refused(second, before, "second");
        }
      }
      if (both) {
        Commit(*s.w, s.sink(), 3);
      } else {
        Rollback(*s.w, s.sink(), 3);
      }
      Commit(*s.w, s.sink(), 4);
      // X keeps its name; the name under X committed unless its inserter (3,
      // inserting first) rolled back. (Was: pinned as observed pending Q227.)
      ExpectEOutcome(b, path, label, drop_first || both, definitions);
      fs::remove(path);
    }
  std::cout << b.name << " name conflicts page_size=" << b.size << ": A (both endings), B, C, D, E (both orders, two endings)\n";
}

// ---- Inserts that move paths (owner Q48 = 1) -----------------------------------------------
// SB_NATIVE_NAME_CASCADE for inserts: a name for the schema in a second
// language, marked default for it, moves the entries in that language below
// the schema (their paths ran through the schema's vector default), in the
// same write. SB_NATIVE_NAME_ROW_V4 (owner Q157 = 1): the insert writes its
// own rows only; the entry below keeps its version and its walked path runs
// through the new name. Also: another transaction's entry below in that
// language while the insert is in progress (owner Q212: it succeeds, its path
// walks through the vector default or the new name; was write_conflict, Q47); a
// second default in that language, which leaves the entry below ambiguous
// (invalid_name, kept); failing each write in turn. (Was: the entry below got
// a cascaded version - its stored full path the new name's then the rest of
// its old one after the vector default's - and the count of identities
// needed when short, cascade_versions_exhausted.)
void NameInsertCascade(const Db& b, const NameTemplate& t, u16 role, std::size_t definitions) {
  const auto path = b.Copy(b.bytes, "insert-cascade.db");
  Session s(b, path);
  const auto schema = t.entry.scope_uuid.value;
  const Uuid language = OtherLanguage(t.entry.language_uuid.value);
  const auto english_row = [&](std::span<const byte> file) {
    return NameRowOf(b, file, [&](const c::CatalogNamePayload& p) {
      const auto* e = std::get_if<c::CatalogNameEntry>(&p);
      return e && e->object_uuid.value == schema && e->language_uuid.value == t.entry.language_uuid.value && e->default_for_language;
    }, "the schema's default entry");
  };
  // A named object below the schema and its name in the second language.
  Begin(s, 2);
  auto file = ReadAll(path);
  const auto named = NamedAfter(b, file, t, role, After(b, file, role), 3501, 2, "w3b_insert_cascade");
  ExpectInsert(b, s, path, Request(2, named.Rows()), "a named object below the schema");
  file = ReadAll(path);
  const auto foreign = EntryLike(named.entry, t, V7(After(b, file, role), 0xd20001), 11, 2, "w3b_insert_objet", language, true,
                                 c::CatalogNameClass::primary);
  // 3c: as above, the leaf can be full at 16 KiB; then new pages.
  ExpectInsertOrGrow(b, s, path, Request(2, {foreign}), "its name in the second language", 7);
  Commit(*s.w, s.sink(), 2);
  const auto pre = ReadAll(path);
  const auto english = std::get<c::CatalogNameEntry>(*english_row(pre).name);
  const auto foreign_entry = std::get<c::CatalogNameEntry>(*foreign.name);
  {
    const auto names = NewestNames(b, pre);
    const auto walked = c::ResolveCatalogNamePath(c::BorrowCatalogNameEntry(foreign_entry), names->index);
    bool through = false;
    for (const auto& component : walked.components) through = through || component.entry.name_entry_uuid.value == english.name_entry_uuid.value;
    Check(walked.ok() && through, "the second-language entry's path runs through the schema's vector default");
  }
  // The schema's name in the second language, default for it, by `n`.
  const auto schema_name = [&](std::span<const byte> file, u64 n, unsigned k, const std::string& text, std::size_t identities) {
    auto row = EntryLike(english_row(file), t, V7(After(b, file, role), 0xd30000 + k), k, n, text, language, true,
                         c::CatalogNameClass::alias);
    auto r = Request(n, {row});
    (void)identities;  // (Was: that many caller-issued cascade identities.)
    for (unsigned i = 0; i < 16; ++i)
      r.new_pages.push_back({V7(kT + 2100000 + 100 * u64{k} + i, 0xfd0000 + k), V7(kT + 2100000 + 100 * u64{k} + i, 0xfe0000 + k)});
    return std::pair{r, std::get<c::CatalogNameEntry>(*row.name)};
  };
  // `dead`: transactions whose versions are not seen (a failed insert's).
  const auto check = [&](std::span<const byte> after, const db::CatalogVersionWriteResult& result, const c::CatalogNameEntry& name,
                         const std::string& label, const std::set<u64>& dead = {}) {
    (void)result;
    const auto newest = NewestEntries(b, after, dead);
    Check(newest.at(foreign.row_uuid).version == foreign.version_uuid, label + ": the second-language entry keeps its version");
    const auto names = NewestNames(b, after, dead);
    const auto walked = c::ResolveCatalogNamePath(c::BorrowCatalogNameEntry(foreign_entry), names->index);
    bool through = false;
    for (const auto& component : walked.components)
      through = through || (component.entry.name_entry_uuid.value == name.name_entry_uuid.value &&
                            component.entry.raw_name_text == name.raw_name_text);
    Check(walked.ok() && through, label + ": its walked path runs through the new name");
  };
  Begin(s, 3);
  const auto begun = ReadAll(path);  // BEGIN wrote the inventory
  // (Was: with no identity the insert was cascade_versions_exhausted, one
  // needed, no row blamed, nothing written; SB_NATIVE_NAME_ROW_V4 needs none.)
  (void)begun;
  {
    // Owner Q247 (SB_NATIVE_NAME_DEFINITION_LOCK): the schema's definition
    // row first. (Was: the insert alone.)
    Touch(b, s.sink(), path, schema, 3, 9611, "the schema's second-language name");
    auto [r, name] = schema_name(ReadAll(path), 3, 21, "w3b_schema_nom", 4);
    const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), r);
    if (!result.ok()) std::cerr << "insert cascade: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "the schema's second-language default name is inserted (was: cascading)");
    check(ReadAll(path), result, name, "the insert");
    std::cout << b.name << " insert cascade page_size=" << b.size << ": " << result.writes << " writes, "
              << result.allocated_pages.size() << " new pages\n";
  }
  // Another transaction's second-language name below the schema while the
  // insert is in progress: owner Q212 (SB_NATIVE_NAME_PATH_CONFLICT_BREAK), its
  // path walks through the schema's vector default whether 3 rolls back, or
  // through 3's new name if 3 commits, so it does not conflict; 4 then rolls
  // back. Page identities, as the leaves may be full. (Was, Q47: write_conflict
  // with 3, no write.)
  Begin(s, 4);
  {
    Touch(b, s.sink(), path, named.definition.metadata.record.header.object_uuid.value, 4, 9612, "a second-language alias");
    file = ReadAll(path);
    const auto alias = EntryLike(named.entry, t, V7(After(b, file, role), 0xd20002), 12, 4, "w3b_insert_alias", language, false,
                                 c::CatalogNameClass::alias);
    auto request = Request(4, {alias});
    request.new_pages = PageIds(9);
    const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), request);
    if (!result.ok()) std::cerr << "insert cascade alias: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "a second-language name below the schema while its second-language default is inserted "
                       "succeeds (Q212; was: write conflict, Q47)");
  }
  Rollback(*s.w, s.sink(), 4);
  Commit(*s.w, s.sink(), 3);
  ExpectNamedVerification(b, path, definitions + 1, "the cascading insert, committed", false, true);
  // A second default in that language: refused by the default index,
  // duplicate_default_name, the new row blamed (SB_NATIVE_NAME_DEFAULT_INDEX,
  // owner Q228 revisited, Q259). (Was: invalid_name for the request, the entry
  // below's scope ambiguous.)
  Begin(s, 5);
  {
    Touch(b, s.sink(), path, schema, 5, 9613, "a second default");
    file = ReadAll(path);
    auto [r, name] = schema_name(file, 5, 22, "w3b_schema_nom_deux", 4);
    const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), r);
    if (result.error != CE::duplicate_default_name) std::cerr << "second default: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.error == CE::duplicate_default_name && result.failed_row == 0u && !result.attempted && ReadAll(path) == file,
          "a second default in one language: duplicate_default_name, nothing written (was invalid_name)");
  }
  Rollback(*s.w, s.sink(), 5);
  // The cascading insert again on copies of the file before it, failing each
  // write in turn; the database verifies; another transaction's insert then
  // cascades the same entry, and verifies.
  unsigned failures = 0;
  for (u32 w = 1; w <= 128; ++w) {
    const auto copy = b.Copy(pre, "insert-cascade-crash.db");
    Session c(b, copy);
    Begin(c, 3);
    Touch(b, c.sink(), copy, schema, 3, 9614, "the cascading insert again");
    auto [r, name] = schema_name(ReadAll(copy), 3, 23, "w3b_schema_nom", 4);
    KindFaultSink sink(c.sink(), KindFaultSink::Kind::write, w);
    const auto result = db::WriteCatalogInsertVersions(sink, GrowingBinding(b), r);
    if (result.ok()) {
      fs::remove(copy);
      break;
    }
    ++failures;
    Check(result.error == CE::write_failed, "a failed write is write_failed");
    Rollback(*c.w, c.sink(), 3);
    if (w <= 3 || w % 4 == 0) ExpectNamedVerification(b, copy, definitions + 1, "after failed insert-cascade write " + std::to_string(w), false, true);
    Begin(c, 4);
    Touch(b, c.sink(), copy, schema, 4, 9615, "the insert after a failed write");
    const auto now = ReadAll(copy);
    auto [next, next_name] = schema_name(now, 4, 24, "w3b_schema_nom", 4);
    const auto done = db::WriteCatalogInsertVersions(c.sink(), GrowingBinding(b), next);
    if (!done.ok()) std::cerr << "after failed insert-cascade write " << w << ": " << db::CatalogVersionWriteErrorName(done.error) << '\n';
    Check(done.ok(), "the insert succeeds after failed write " + std::to_string(w));
    check(ReadAll(copy), done, next_name, "the insert after failed write " + std::to_string(w), {3});
    Commit(*c.w, c.sink(), 4);
    if (w <= 3 || w % 4 == 0) ExpectNamedVerification(b, copy, definitions + 1, "the insert after failed write " + std::to_string(w), false, true);
    fs::remove(copy);
  }
  Check(failures > 0, "the cascading insert has failure points");
  std::cout << b.name << " insert cascade crashes page_size=" << b.size << " failure points " << failures << '\n';
  fs::remove(path);
}

// ---- The catalog-change audit event (W3b-2a, owner Q31 = 1, Q49 = 1, Q50 = 1) -------------
// The create's construction-intent row (role 6): the template an event row's
// metadata starts from (its owner, schema and parent), and its intent.
// (Retired with owner Q228 revisited, 2026-11-16: ExpectDefaultRaceWrite and
// ExpectDefaultRaceVerification, which pinned as observed "Q226 case 4" - two
// transactions each adding a default of A in one language both succeeded and
// committed, then startup refused at the path verifier,
// duplicate_language_default. The default index refuses the second now:
// NameRowConflicts case 4 and NameDefaults.)
// ---- Name conflicts that remain (owner Q226) ------------------------------------------------
// SB_NATIVE_NAME_CONFLICT_WRITE_WRITE_ONLY (owner Q226, 2026-11-15): the only
// name conflicts between transactions are (1) write-write on the same name row
// and (2) name-key uniqueness in a scope (the second writer of one own-lane
// key in one scope, profile, language lane and collision group gets
// write_conflict). Written out here (new cases, Q226):
//  1. same row: 3 renames A's entry, in progress; 4's rename and 4's drop of
//     the same row are write_conflict with 3, no write; 3 rolls back; 4's
//     rename succeeds, commits and verifies;
//  2. uniqueness, rename first: 5 renames A to K, in progress; 6 inserts an
//     object named K in the same scope: write_conflict with 5;
//  3. uniqueness, insert first: 7 inserts an object named K2, in progress; 8
//     renames A to K2: write_conflict with 7;
//  4. two transactions each add a default of A in one language
//     (SB_NATIVE_NAME_DEFAULT_INDEX, owner Q228 revisited, Q259): the second
//     insert is a write_conflict with the first through the default index (no
//     definition row written); with the definition row written first (Q247)
//     the second transaction's write of that row conflicts instead. (Was:
//     both committed, then startup refused duplicate_language_default.)
void NameRowConflicts(const Db& b, const NameTemplate& t, u16 role, std::size_t definitions) {
  const auto path = b.Copy(b.bytes, "row-conflicts.db");
  Session s(b, path);
  const auto insert = [&](u64 n, const Named& named) {
    auto r = Request(n, named.Rows());
    r.new_pages = PageIds(9);
    return db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), r);
  };
  const auto rename = [&](const db::CatalogInsertRow& base, const Uuid& predecessor, u64 n, unsigned k,
                          const std::string& text, bool drop = false) {
    auto e = Keyed(std::get<c::CatalogNameEntry>(*base.name), t, text);
    if (drop) {
      e.lifecycle_state = c::CatalogNameLifecycle::dropped;
      e.dropped_transaction_uuid = {UuidKind::transaction, TxId(n)};
    }
    auto r = NameSuccessor(base, predecessor, n, VersionId(k), c::CatalogNamePayload{e}, drop);
    for (unsigned i = 0; i < 16; ++i)
      r.new_pages.push_back({V7(kT + 2300000 + 20 * u64{k} + i, 0xf70000 + k), V7(kT + 2300000 + 20 * u64{k} + i, 0xf80000 + k)});
    return r;
  };
  const auto expect_conflict = [&](const db::CatalogVersionWriteResult& result, u64 blocker, const std::string& label,
                                   std::span<const byte> before) {
    if (result.error != CE::write_conflict || result.blocker_order != blocker)
      std::cerr << label << ": got " << db::CatalogVersionWriteErrorName(result.error) << " blocker "
                << (result.blocker_order ? static_cast<long long>(*result.blocker_order) : -1) << '\n';
    Check(result.error == CE::write_conflict && result.blocker_order == blocker && !result.attempted &&
              ReadAll(path) == std::vector<byte>(before.begin(), before.end()),
          label + ": write_conflict with " + std::to_string(blocker) + ", no write");
  };
  // A, committed.
  Begin(s, 2);
  auto file = ReadAll(path);
  const auto a = NamedAfter(b, file, t, role, After(b, file, role), 3701, 2, "w3b_ww_a");
  {
    const auto result = insert(2, a);
    if (!result.ok()) std::cerr << "A: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "Q226: a named object A");
  }
  Commit(*s.w, s.sink(), 2);
  // 1. Same row.
  Begin(s, 3);
  {
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), rename(a.entry, a.entry.version_uuid, 3, 9801, "w3b_ww_a3"));
    if (!result.ok()) std::cerr << "1: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "Q226 1: 3 renames A, in progress");
  }
  Begin(s, 4);
  file = ReadAll(path);
  expect_conflict(db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), rename(a.entry, a.entry.version_uuid, 4, 9802, "w3b_ww_a4")),
                  3, "Q226 1: 4 renames the row 3 is renaming", file);
  expect_conflict(db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), rename(a.entry, a.entry.version_uuid, 4, 9803, "w3b_ww_a", true)),
                  3, "Q226 1: 4 drops the row 3 is renaming", file);
  Rollback(*s.w, s.sink(), 3);
  const auto r4 = rename(a.entry, a.entry.version_uuid, 4, 9804, "w3b_ww_a4");
  {
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), r4);
    if (!result.ok()) std::cerr << "1 after: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "Q226 1: 3 rolled back, 4's rename succeeds");
  }
  Commit(*s.w, s.sink(), 4);
  ExpectNamedVerification(b, path, definitions + 1, "Q226 1: A renamed by 4", false, true);
  const auto a_now = AsRow(r4);
  // 2. Uniqueness, rename first.
  Begin(s, 5);
  {
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), rename(a_now, r4.version_uuid, 5, 9805, "w3b_ww_k1"));
    if (!result.ok()) std::cerr << "2: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "Q226 2: 5 renames A to K, in progress");
  }
  Begin(s, 6);
  file = ReadAll(path);
  {
    const auto result = insert(6, NamedAfter(b, file, t, role, After(b, file, role), 3702, 6, "w3b_ww_k1"));
    expect_conflict(result, 5, "Q226 2: 6 inserts an object named K in the scope while 5's rename to K is in progress",
                    file);
    Check(result.failed_row == 2u, "Q226 2: the entry is the row refused");
  }
  Rollback(*s.w, s.sink(), 6);
  Rollback(*s.w, s.sink(), 5);
  // 3. Uniqueness, insert first.
  Begin(s, 7);
  file = ReadAll(path);
  {
    const auto result = insert(7, NamedAfter(b, file, t, role, After(b, file, role), 3703, 7, "w3b_ww_k2"));
    if (!result.ok()) std::cerr << "3: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "Q226 3: 7 inserts an object named K2, in progress");
  }
  Begin(s, 8);
  file = ReadAll(path);
  expect_conflict(db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), rename(a_now, r4.version_uuid, 8, 9806, "w3b_ww_k2")),
                  7, "Q226 3: 8 renames A to K2 while 7's insert of K2 is in progress", file);
  Rollback(*s.w, s.sink(), 8);
  Rollback(*s.w, s.sink(), 7);
  // 4. Two transactions each add a default of A in one language
  // (SB_NATIVE_NAME_DEFAULT_INDEX). (Was: both committed; startup refused.)
  const Uuid language = OtherLanguage(t.entry.language_uuid.value);
  const auto a_object = a.definition.metadata.record.header.object_uuid.value;
  Begin(s, 9);
  Touch(b, s.sink(), path, a_object, 9, 9811, "Q228 4: 9's French default");
  file = ReadAll(path);
  {
    auto r = Request(9, {EntryLike(a_now, t, V7(After(b, file, role), 0xd40001), 31, 9, "w3b_ww_fr_one", language, true,
                                   c::CatalogNameClass::alias)});
    r.new_pages = PageIds(9);
    const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), r);
    if (!result.ok()) std::cerr << "4 first: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "Q228 4: 9 adds A's default in a second language, in progress");
  }
  Begin(s, 10);
  file = ReadAll(path);
  {
    auto r = Request(10, {EntryLike(a_now, t, V7(After(b, file, role), 0xd40002), 32, 10, "w3b_ww_fr_two", language, true,
                                    c::CatalogNameClass::alias)});
    r.new_pages = PageIds(9);
    const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), r);
    expect_conflict(result, 9, "Q228 4: 10 adds a second default of A in that language (the default index)", file);
    expect_conflict(TouchDefinition(b, s.sink(), path, a_object, 10, 9812), 9,
                    "Q228 4: 10 writes A's definition row (Q247)", file);
  }
  Rollback(*s.w, s.sink(), 10);
  Commit(*s.w, s.sink(), 9);
  ExpectNamedVerification(b, path, definitions + 1, "Q228 4: 9's default committed", false, true);
  fs::remove(path);
  std::cout << b.name << " name row conflicts page_size=" << b.size << ": same row, uniqueness both orders, default index (Q228)\n";
}

// ---- Name list rules (owner Q227, Q235 = 1, Q228 revisited, Q247, Q249, Q250; 2026-11-15/16) --
// SEARCH_KEY: SB_NATIVE_NAME_LAST_NAME, SB_NATIVE_NAME_DEFAULT_IN_USE,
// SB_NATIVE_NAME_DEFAULT_INDEX, SB_NATIVE_NAME_DEFAULT_SWITCH,
// SB_NATIVE_NAME_DEFINITION_LOCK, SB_NATIVE_NAME_DROP_CASCADE,
// SB_NATIVE_NAME_LANGUAGE_READ_ONLY. Written out here (new, 2026-11-16):
//  1. a non-default name of several dropped (definition row first): succeeds;
//     without the definition row: definition_not_locked (also ADD NAME);
//  2. the object default, or a language default, dropped while other names
//     exist: default_name_in_use (Q235 = 1, no promotion);
//  3. AS DEFAULT as one request writing two entry rows, then the old default
//     dropped, one transaction: succeeds, verifies;
//  4. SET DEFAULT LANGUAGE: default_for_object moved to the other language's
//     default (two entry rows); the old default language keeps its default;
//  5. a successor changing an entry's language: name_language_read_only;
//  6. the default index: a pending clear of the French default against
//     another transaction's new French default (write_conflict: unique-index
//     semantics), a committed default against an insert
//     (duplicate_default_name), a pending default against an insert
//     (write_conflict);
//  7. switch vs switch, switch vs drop of either row, drop vs drop (the last
//     two names besides the default), in both orders: the second
//     transaction's definition row write conflicts (Q247), and its name row
//     write conflicts on the same row where the rows meet;
//  8. an object's only name, or its vector, dropped: object_last_name;
//  9. the object dropped: its definition's drop drops its vector and entries
//     (Q249), verifies without it.
void NameDefaults(const Db& b, const NameTemplate& t, u16 role, std::size_t definitions) {
  const auto path = b.Copy(b.bytes, "name-defaults.db");
  Session s(b, path);
  const Uuid english = t.entry.language_uuid.value;
  const Uuid french = OtherLanguage(english);
  unsigned next_k = 9850;
  const auto write = [&](const db::CatalogVersionRequest& r, const std::string& label) {
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), r);
    if (!result.ok()) std::cerr << label << ": " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), label + ": written");
  };
  const auto refused = [&](const db::CatalogVersionRequest& r, CE error, const std::string& label, std::optional<u64> blocker = {}) {
    const auto before = ReadAll(path);
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), r);
    if (result.error != error || result.blocker_order != blocker)
      std::cerr << label << ": got " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.error == error && result.blocker_order == blocker && !result.attempted && ReadAll(path) == before,
          label + ": " + db::CatalogVersionWriteErrorName(error) + ", nothing written");
  };
  // Each insert its own page identities (a page identity is used once per
  // database).
  unsigned page_seed = 60;
  const auto insert = [&](u64 n, std::vector<db::CatalogInsertRow> rows) {
    auto r = Request(n, std::move(rows));
    r.new_pages = PageIds(page_seed++);
    return db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), r);
  };
  // An entry's newest version, as a successor by n with `change` applied.
  const auto entry_successor = [&](const Uuid& id, u64 n, const std::function<void(c::CatalogNameEntry&)>& change,
                                   bool drop = false) {
    const auto row = NameRowSeen(b, path, n, [&](const c::CatalogNamePayload& p) {
      const auto* e = std::get_if<c::CatalogNameEntry>(&p);
      return e && e->name_entry_uuid.value == id;
    }, "the entry");
    auto e = std::get<c::CatalogNameEntry>(*row.name);
    change(e);
    if (drop) {
      e.lifecycle_state = c::CatalogNameLifecycle::dropped;
      e.dropped_transaction_uuid = {UuidKind::transaction, TxId(n)};
    }
    auto r = NameSuccessor(row, row.version_uuid, n, VersionId(++next_k), c::CatalogNamePayload{e}, drop);
    for (unsigned i = 0; i < 8; ++i)
      r.new_pages.push_back({V7(kT + 3900000 + 20 * u64{next_k} + i, 0x700000 + next_k), V7(kT + 3900000 + 20 * u64{next_k} + i, 0x710000 + next_k)});
    return r;
  };
  const auto drop_entry = [&](const Uuid& id, u64 n) { return entry_successor(id, n, [](c::CatalogNameEntry&) {}, true); };
  // AS DEFAULT / SET DEFAULT LANGUAGE: `from` changed by from_change, `to` by
  // to_change, one request (SB_NATIVE_NAME_DEFAULT_SWITCH).
  const auto switch_request = [&](const Uuid& from, const Uuid& to, u64 n, const std::function<void(c::CatalogNameEntry&)>& from_change,
                                  const std::function<void(c::CatalogNameEntry&)>& to_change) {
    auto r = entry_successor(from, n, from_change);
    const auto pair = entry_successor(to, n, to_change);
    r.paired = db::CatalogVersionRequest::PairedName{pair.row_uuid, pair.predecessor_version_uuid, pair.version_uuid, pair.metadata,
                                                      *pair.name};
    return r;
  };
  const auto as_default = [&](const Uuid& from, const Uuid& to, u64 n, bool object) {
    return switch_request(from, to, n,
                          [&](c::CatalogNameEntry& e) {
                            e.default_for_language = false;
                            if (object) e.default_for_object = false;
                          },
                          [&](c::CatalogNameEntry& e) {
                            e.default_for_language = true;
                            if (object) e.default_for_object = true;
                          });
  };
  const auto flags_of = [&](const Uuid& id, u64 n) {
    const auto row = NameRowSeen(b, path, n, [&](const c::CatalogNamePayload& p) {
      const auto* e = std::get_if<c::CatalogNameEntry>(&p);
      return e && e->name_entry_uuid.value == id;
    }, "the entry");
    const auto& e = std::get<c::CatalogNameEntry>(*row.name);
    return std::pair{e.default_for_language, e.default_for_object};
  };
  const auto touch = [&](const Uuid& object, u64 n, const std::string& label) { Touch(b, s.sink(), path, object, n, ++next_k, label); };
  const auto id_of = [](const db::CatalogInsertRow& row) { return std::get<c::CatalogNameEntry>(*row.name).name_entry_uuid.value; };
  // A (English default, English alias, French default, French alias), B (one
  // name), C (a default and two aliases). Committed.
  Begin(s, 2);
  auto file = ReadAll(path);
  const auto a = NamedAfter(b, file, t, role, After(b, file, role), 3801, 2, "w3b_nd_a");
  Check(insert(2, a.Rows()).ok(), "names: a named object A");
  const auto a_object = a.definition.metadata.record.header.object_uuid.value;
  const auto a_default = id_of(a.entry);
  file = ReadAll(path);
  const auto a_alias = EntryLike(a.entry, t, V7(After(b, file, role), 0xd50001), 51, 2, "w3b_nd_a_alias", english, false,
                                 c::CatalogNameClass::alias);
  const auto a_fr = EntryLike(a.entry, t, V7(After(b, file, role), 0xd50002), 52, 2, "w3b_nd_a_un", french, true,
                              c::CatalogNameClass::primary);
  const auto a_fr2 = EntryLike(a.entry, t, V7(After(b, file, role), 0xd50003), 53, 2, "w3b_nd_a_deux", french, false,
                               c::CatalogNameClass::alias);
  Check(insert(2, {a_alias, a_fr, a_fr2}).ok(), "names: A's alias and its French names (A's definition is 2's)");
  file = ReadAll(path);
  const auto bn = NamedAfter(b, file, t, role, After(b, file, role), 3802, 2, "w3b_nd_b");
  Check(insert(2, bn.Rows()).ok(), "names: a named object B");
  const auto b_object = bn.definition.metadata.record.header.object_uuid.value;
  file = ReadAll(path);
  const auto cn = NamedAfter(b, file, t, role, After(b, file, role), 3803, 2, "w3b_nd_c");
  Check(insert(2, cn.Rows()).ok(), "names: a named object C");
  const auto c_object = cn.definition.metadata.record.header.object_uuid.value;
  file = ReadAll(path);
  const auto c1 = EntryLike(cn.entry, t, V7(After(b, file, role), 0xd50004), 54, 2, "w3b_nd_c_un", english, false, c::CatalogNameClass::alias);
  const auto c2 = EntryLike(cn.entry, t, V7(After(b, file, role), 0xd50005), 55, 2, "w3b_nd_c_deux", english, false, c::CatalogNameClass::alias);
  Check(insert(2, {c1, c2}).ok(), "names: C's two aliases");
  Commit(*s.w, s.sink(), 2);
  ExpectNamedVerification(b, path, definitions + 3, "names: A, B and C committed", false, true);

  // 1. A non-default name dropped; the definition row first.
  Begin(s, 3);
  refused(drop_entry(id_of(a_fr2), 3), CE::definition_not_locked, "names 1: a name dropped without the definition row (Q247)");
  file = ReadAll(path);
  {
    const auto result = insert(3, {EntryLike(a.entry, t, V7(After(b, file, role), 0xd50006), 56, 3, "w3b_nd_a_trois", french, false,
                                             c::CatalogNameClass::alias)});
    Check(result.error == CE::definition_not_locked && result.failed_row == 0u && ReadAll(path) == file,
          "names 1: ADD NAME without the definition row: definition_not_locked, nothing written (Q247)");
  }
  touch(a_object, 3, "names 1");
  write(drop_entry(id_of(a_fr2), 3), "names 1: A's French alias (not a default) dropped");
  Commit(*s.w, s.sink(), 3);
  ExpectNamedVerification(b, path, definitions + 3, "names 1: the alias dropped, committed", false, true);

  // 2. A default dropped while other names exist (Q235 = 1).
  Begin(s, 4);
  touch(a_object, 4, "names 2");
  refused(drop_entry(a_default, 4), CE::default_name_in_use, "names 2: A's object default dropped");
  refused(drop_entry(id_of(a_fr), 4), CE::default_name_in_use, "names 2: A's French default dropped");
  Rollback(*s.w, s.sink(), 4);

  // 3. AS DEFAULT (two entry rows, one request), then the old default dropped
  // in the SAME transaction (owner Q263 = 1, 2026-11-18,
  // SB_CATALOG_OWN_VERSION_MOVE): the drop replaces this transaction's own
  // version in place (Q88); a drop version is longer than the version it
  // replaces, and where it no longer fits its page (32 KiB here) the writer
  // moves it to another page instead of refusing. All five page sizes run
  // this. (Was: the drop in a transaction of its own, because the switching
  // transaction's drop was refused relation_full at 32 KiB - "a writer
  // limitation reported".)
  Begin(s, 5);
  touch(a_object, 5, "names 3");
  write(as_default(a_default, id_of(a_alias), 5, true), "names 3: A's alias AS DEFAULT (English, the object default)");
  Check(flags_of(id_of(a_alias), 5) == std::pair{true, true} && flags_of(a_default, 5) == std::pair{false, false},
        "names 3: the flags moved");
  write(drop_entry(a_default, 5),
        "names 3 (Q263 = 1): the old object default dropped in the switching transaction, its own version replaced "
        "(moved to another page where it no longer fits; was relation_full at 32 KiB)");
  Commit(*s.w, s.sink(), 5);
  ExpectNamedVerification(b, path, definitions + 3, "names 3: default switched and the old one dropped in one transaction, committed", false, true);
  // Transaction 6 (its number kept): after the switch the French language
  // default is still in use (Q235 = 1), so its drop is refused as before.
  Begin(s, 6);
  touch(a_object, 6, "names 3 after");
  refused(drop_entry(id_of(a_fr), 6), CE::default_name_in_use, "names 3: A's French default dropped after the switch");
  Commit(*s.w, s.sink(), 6);
  ExpectNamedVerification(b, path, definitions + 3, "names 3: nothing else changed, committed", false, true);

  // 4. SET DEFAULT LANGUAGE: the object default moves to the French default.
  Begin(s, 7);
  touch(a_object, 7, "names 4");
  write(switch_request(id_of(a_alias), id_of(a_fr), 7, [](c::CatalogNameEntry& e) { e.default_for_object = false; },
                       [](c::CatalogNameEntry& e) { e.default_for_object = true; }),
        "names 4: SET DEFAULT LANGUAGE to French");
  Check(flags_of(id_of(a_fr), 7) == std::pair{true, true} && flags_of(id_of(a_alias), 7) == std::pair{true, false},
        "names 4: French is the object default; English keeps its language default");
  refused(drop_entry(id_of(a_alias), 7), CE::default_name_in_use, "names 4: the English default dropped after the switch");
  Commit(*s.w, s.sink(), 7);
  ExpectNamedVerification(b, path, definitions + 3, "names 4: SET DEFAULT LANGUAGE, committed", false, true);

  // 5. An entry's language is read-only (Q250).
  Begin(s, 8);
  touch(a_object, 8, "names 5");
  refused(entry_successor(id_of(a_alias), 8, [&](c::CatalogNameEntry& e) {
            e.language_uuid = c::CatalogLanguageIdentity(french);
            e.default_for_language = false;
          }),
          CE::name_language_read_only, "names 5: an entry moved to another language (Q250)");
  Rollback(*s.w, s.sink(), 8);

  // 6. The default index (unique-index semantics).
  Begin(s, 9);
  touch(a_object, 9, "names 6");
  // 9 clears the English language default (A's alias; French is the object
  // default, so English falls back to it): allowed alone.
  write(entry_successor(id_of(a_alias), 9, [](c::CatalogNameEntry& e) { e.default_for_language = false; }),
        "names 6: 9 clears A's English default");
  Begin(s, 10);
  file = ReadAll(path);
  {
    // 10 inserts a new English default for A (no definition row: the index
    // decides first): the alias's committed version is the default and 9's
    // clear is pending.
    const auto result = insert(10, {EntryLike(a.entry, t, V7(After(b, file, role), 0xd50007), 57, 10, "w3b_nd_a_quatre", english, true,
                                              c::CatalogNameClass::alias)});
    Check(result.error == CE::write_conflict && result.blocker_order == 9u && ReadAll(path) == file,
          "names 6: a new English default while 9's clear of the committed one is in progress: write_conflict with 9");
  }
  Rollback(*s.w, s.sink(), 10);
  Rollback(*s.w, s.sink(), 9);
  Begin(s, 11);
  file = ReadAll(path);
  {
    const auto result = insert(11, {EntryLike(a.entry, t, V7(After(b, file, role), 0xd50008), 58, 11, "w3b_nd_a_cinq", english, true,
                                              c::CatalogNameClass::alias)});
    Check(result.error == CE::duplicate_default_name && ReadAll(path) == file,
          "names 6: a second English default against the committed one: duplicate_default_name");
  }
  Rollback(*s.w, s.sink(), 11);

  // 7. Concurrency, both orders. C: c0 (default), c1, c2.
  const auto c0 = id_of(cn.entry);
  u64 tx = 12;
  for (const bool first_is_switch : {true, false}) {
    // switch vs switch: the first switches C's default c0 -> c1; the second
    // then tries c0 -> c2. "first_is_switch": the transaction begun first
    // writes first; else the one begun second does.
    u64 one = tx++, two = tx++;
    Begin(s, one);
    Begin(s, two);
    const u64 first = first_is_switch ? one : two, second = first_is_switch ? two : one;
    touch(c_object, first, "names 7 switch");
    write(as_default(c0, id_of(c1), first, true), "names 7: the first switch, in progress");
    file = ReadAll(path);
    const auto expect = [&](const db::CatalogVersionWriteResult& result, const std::string& label) {
      if (result.error != CE::write_conflict || result.blocker_order != first)
        std::cerr << label << ": got " << db::CatalogVersionWriteErrorName(result.error) << '\n';
      Check(result.error == CE::write_conflict && result.blocker_order == first && ReadAll(path) == file,
            label + ": write_conflict with the first, nothing written");
    };
    expect(TouchDefinition(b, s.sink(), path, c_object, second, ++next_k), "names 7: switch vs switch, the definition row");
    expect(db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), as_default(c0, id_of(c2), second, true)),
           "names 7: switch vs switch, the old default's row");
    expect(db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), drop_entry(c0, second)),
           "names 7: switch vs drop of the old default's row");
    expect(db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), drop_entry(id_of(c1), second)),
           "names 7: switch vs drop of the new default's row");
    Rollback(*s.w, s.sink(), second);
    Rollback(*s.w, s.sink(), first);
    // drop vs switch: the first drops c1 (not a default); the second's switch
    // to c1 meets it.
    one = tx++;
    two = tx++;
    Begin(s, one);
    Begin(s, two);
    const u64 dropper = first_is_switch ? one : two, other = first_is_switch ? two : one;
    const auto expect_from = [&](const db::CatalogVersionWriteResult& result, const std::string& label) {
      if (result.error != CE::write_conflict || result.blocker_order != dropper)
        std::cerr << label << ": got " << db::CatalogVersionWriteErrorName(result.error) << '\n';
      Check(result.error == CE::write_conflict && result.blocker_order == dropper && ReadAll(path) == file,
            label + ": write_conflict with the first, nothing written");
    };
    touch(c_object, dropper, "names 7 drop");
    write(drop_entry(id_of(c1), dropper), "names 7: the first drops c1, in progress");
    file = ReadAll(path);
    expect_from(TouchDefinition(b, s.sink(), path, c_object, other, ++next_k), "names 7: drop vs switch, the definition row");
    expect_from(db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), as_default(c0, id_of(c1), other, true)),
                "names 7: drop vs switch, the dropped row");
    // drop vs drop: the second drops c2, the last name besides the default.
    expect_from(TouchDefinition(b, s.sink(), path, c_object, other, ++next_k), "names 7: drop vs drop, the definition row");
    refused(drop_entry(id_of(c2), other), CE::definition_not_locked, "names 7: drop vs drop without the definition row");
    Rollback(*s.w, s.sink(), other);
    Rollback(*s.w, s.sink(), dropper);
  }
  ExpectNamedVerification(b, path, definitions + 3, "names 7: every concurrent attempt rolled back", false, true);

  // 8. B's only name, and B's vector.
  const u64 t8 = tx++;
  Begin(s, t8);
  refused(drop_entry(id_of(bn.entry), t8), CE::object_last_name, "names 8: B's only name dropped");
  {
    auto v = std::get<c::CatalogNameVector>(*bn.vector.name);
    v.lifecycle_state = c::CatalogNameLifecycle::dropped;
    refused(NameSuccessor(bn.vector, bn.vector.version_uuid, t8, VersionId(++next_k), c::CatalogNamePayload{v}, true),
            CE::object_last_name, "names 8: B's vector dropped while B stays");
  }
  Rollback(*s.w, s.sink(), t8);

  // 9. The object dropped: its names with it (Q249).
  const u64 t9 = tx++;
  Begin(s, t9);
  {
    RoleScope scope(b, role);
    const auto rel = ReadRelation(b, ReadAll(path));
    auto drop = Successor(b, rel, bn.definition.row_uuid, bn.definition.version_uuid, t9, VersionId(++next_k), true);
    const auto short_of = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), drop);
    Check(short_of.error == CE::dependent_versions_exhausted && short_of.cascade_needed == 2,
          "names 9: the object's drop needs identities for its vector and entry");
    for (unsigned i = 0; i < 2; ++i) drop.dependent_versions.push_back(V7(kT + 3950000 + i, 0x720000 + i));
    for (unsigned i = 0; i < 8; ++i) drop.new_pages.push_back({V7(kT + 3960000 + i, 0x730000 + i), V7(kT + 3960000 + i, 0x740000 + i)});
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), drop);
    if (!result.ok()) std::cerr << "names 9: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok() && result.dependents.size() == 2, "names 9: B dropped with its vector and entry");
  }
  Commit(*s.w, s.sink(), t9);
  ExpectNamedVerification(b, path, definitions + 2, "names 9: B dropped with its names, committed", true, true);
  fs::remove(path);
  std::cout << b.name << " name defaults page_size=" << b.size
            << ": lock, default in use, AS DEFAULT, SET DEFAULT LANGUAGE, language read-only, default index, "
               "concurrency both orders, last name, object drop\n";
}

// ---- A name too long for the page, after create (owner Q225) ------------------------------
// SB_NATIVE_NAME_KEY_EXCEEDS_PAGE_CAPACITY (owner Q225 = yes, 2026-11-15): a
// name whose name-tree cell does not fit a quarter of the page is refused with
// its own code, name_key_exceeds_page_capacity, by an insert and by a rename,
// with no write. 500 four-byte scalars (2,000 octets; the default pack admits
// 512 scalars): at 8 KiB past the page limit (Q145: 443 scalars for the
// database's own name); at 16 KiB and above it fits, and the write succeeds.
// (Was: invalid_insert for the insert, invalid_successor for the rename; no
// case covered it.)
void NameKeyPageCapacity(const Db& b, const NameTemplate& t, u16 role) {
  const auto path = b.Copy(b.bytes, "name-key-capacity.db");
  Session s(b, path);
  std::string text;
  for (int i = 0; i < 500; ++i) text += "\xf0\x9f\x98\x80";
  const bool over = b.size == 8192;
  const CE want = over ? CE::name_key_exceeds_page_capacity : CE::none;
  Begin(s, 2);
  auto file = ReadAll(path);
  {
    auto r = Request(2, NamedAfter(b, file, t, role, After(b, file, role), 3704, 2, text).Rows());
    r.new_pages = PageIds(9);
    const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), r);
    if (result.error != want) std::cerr << "Q225 insert: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.error == want && (!over || (!result.attempted && ReadAll(path) == file)),
          over ? "Q225: an insert of a 500-scalar four-byte name at 8 KiB: name_key_exceeds_page_capacity, no write "
                 "(was: invalid_insert)"
               : "Q225: an insert of a 500-scalar four-byte name fits a larger page");
  }
  Rollback(*s.w, s.sink(), 2);
  Begin(s, 3);
  file = ReadAll(path);
  {
    const auto r = ScopeRename(b, t, file, 3, 9807, 0, text, {2});
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), r);
    if (result.error != want) std::cerr << "Q225 rename: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.error == want && (!over || (!result.attempted && ReadAll(path) == file)),
          over ? "Q225: a rename to a 500-scalar four-byte name at 8 KiB: name_key_exceeds_page_capacity, no write "
                 "(was: invalid_successor)"
               : "Q225: a rename to a 500-scalar four-byte name fits a larger page");
  }
  Rollback(*s.w, s.sink(), 3);
  std::cout << b.name << " name key capacity page_size=" << b.size << ": " << (over ? "refused" : "fits") << '\n';
  fs::remove(path);
}

std::pair<c::CatalogMetadataVersion, c::CatalogConstructionIntent> ConstructionIntentOf(const Db& b, std::span<const byte> file) {
  RoleScope scope(b, 6);
  const auto rel = ReadRelation(b, file);
  for (const auto& l : rel.leaves)
    for (const auto& [version, m] : l.metadata)
      if (m.object_subtype == scratchbird::core::catalog::CatalogObjectSubtype::node_construction_intent) {
        const auto intent = c::DecodeCatalogConstructionIntent(m.record.payload);
        Check(intent.ok(), "the create's construction intent decodes");
        return {m, *intent.record};
      }
  Check(false, "the create's construction intent is found");
  return {};
}
// A catalog.metadata_change event for transaction `n`, written as written by
// the caller: payload as given, row metadata from the construction intent's
// with the event as its object and its own audit anchor, first version by `n`.
c::CatalogMetadataChange ChangeEventPayload(const c::CatalogConstructionIntent& intent, const Uuid& event, u64 n, u64 generation) {
  c::CatalogMetadataChange p;
  p.event_uuid = event;
  p.database_uuid = intent.database_uuid;
  p.engine_uuid = intent.engine_uuid;
  p.origin_transaction_uuid = {UuidKind::transaction, TxId(n)};
  p.origin_local_transaction_id = n;
  p.event_time_utc_us = intent.event_time_utc_us + 1000 * n;
  p.catalog_generation = generation;
  p.event = c::MetadataChangeAuditEvent::metadata_change;
  p.event_class = c::MetadataChangeAuditClass::metadata_change;
  p.policy_decision = c::MetadataChangeAuditDecision::not_evaluated;
  p.redaction = c::MetadataChangeAuditRedaction::safe_message_only;
  return p;
}
db::CatalogInsertRow ChangeEventRow(const Db& b, std::span<const byte> file, u64 n, const Uuid& key, unsigned k,
                                    const std::function<void(c::CatalogMetadataChange&)>& edit = {}) {
  const auto [like, intent] = ConstructionIntentOf(b, file);
  const Uuid event = V7(Ms(key), 0x790000 + k);
  auto p = ChangeEventPayload(intent, event, n, like.catalog_generation);
  if (edit) edit(p);
  std::array<byte, c::kCatalogMetadataChangeMaxBytes> out{};
  const auto encoded = c::EncodeCatalogMetadataChangeInto(p, out);
  Check(encoded.ok(), "the event encodes");
  auto m = like;
  m.record.header.object_uuid = {UuidKind::object, event};
  m.record.header.row_uuid = {UuidKind::row, key};
  m.record.payload.assign(reinterpret_cast<const char*>(encoded.bytes.data()), encoded.bytes.size());
  m.object_subtype = scratchbird::core::catalog::CatalogObjectSubtype::catalog_metadata_change;
  m.audit_uuid = {UuidKind::object, event};
  m.creator_transaction_uuid = {UuidKind::transaction, TxId(n)};
  m.creator_local_transaction_id = n;
  m.definition_version = 1;
  return {6, key, V7(Ms(key), 0x7a0000 + k), m, std::nullopt};
}
// The codec, against the registry's carrier (catalog_metadata_change_v1):
// extents 232 / 256, a round trip, and each refused value.
void MetadataChangeCodec(const Db& b) {
  const auto [like, intent] = ConstructionIntentOf(b, b.bytes);
  const auto event = V7(kT + 2200000, 0x790001);
  auto p = ChangeEventPayload(intent, event, 2, 1);
  std::array<byte, c::kCatalogMetadataChangeMaxBytes> out{};
  const auto encoded = c::EncodeCatalogMetadataChangeInto(p, out);
  Check(encoded.ok() && encoded.bytes.size() == 232 && c::CatalogMetadataChangeEncodedBytes(p) == std::optional<std::size_t>{232},
        "codec: 232 bytes without an actor, as the carrier states");
  const std::string_view bytes(reinterpret_cast<const char*>(encoded.bytes.data()), encoded.bytes.size());
  Check(c::IsCatalogMetadataChangePayload(bytes) && !c::IsCatalogConstructionIntentPayload(bytes), "codec: its own schema id");
  const auto back = c::DecodeCatalogMetadataChange(bytes);
  Check(back.ok() && back.record->event_uuid == event && back.record->origin_local_transaction_id == 2 &&
            back.record->database_uuid == intent.database_uuid && !back.record->actor_uuid,
        "codec: a round trip");
  auto with_actor = p;
  with_actor.actor_uuid = scratchbird::core::platform::TypedUuid{UuidKind::principal, V7(kT + 2200001, 0x790002)};
  Check(c::CatalogMetadataChangeEncodedBytes(with_actor) == std::optional<std::size_t>{256}, "codec: 256 bytes with an actor");
  const std::vector<std::pair<std::string, std::function<void(c::CatalogMetadataChange&)>>> refused{
      {"no origin number", [](auto& r) { r.origin_local_transaction_id = 0; }},
      {"no event time", [](auto& r) { r.event_time_utc_us = 0; }},
      {"no catalog generation", [](auto& r) { r.catalog_generation = 0; }},
      {"another decision", [](auto& r) { r.policy_decision = static_cast<c::MetadataChangeAuditDecision>(2); }},
      {"another class", [](auto& r) { r.event_class = static_cast<c::MetadataChangeAuditClass>(2); }},
      {"another name", [](auto& r) { r.event = static_cast<c::MetadataChangeAuditEvent>(2); }},
      {"another redaction", [](auto& r) { r.redaction = static_cast<c::MetadataChangeAuditRedaction>(2); }},
      {"the engine is the database", [&](auto& r) { r.engine_uuid = r.database_uuid; }},
      {"the origin is not a transaction", [](auto& r) { r.origin_transaction_uuid.kind = UuidKind::object; }},
      {"an actor that is not a principal",
       [](auto& r) { r.actor_uuid = scratchbird::core::platform::TypedUuid{UuidKind::object, V7(kT + 2200002, 0x790003)}; }}};
  for (const auto& [what, edit] : refused) {
    auto r = p;
    edit(r);
    std::array<byte, c::kCatalogMetadataChangeMaxBytes> o{};
    Check(!c::EncodeCatalogMetadataChangeInto(r, o).ok() && !c::CatalogMetadataChangeEncodedBytes(r), "codec refuses: " + what);
  }
  std::cout << b.name << " metadata change codec page_size=" << b.size << ": 232/256 bytes, " << refused.size() << " refusals\n";
}
// SB_AUDIT_CATALOG_METADATA_CHANGE (W3b-2a, W3b-2b): a committed change whose
// definition cites its transaction's event passes FULL open verification; name
// rows being data (Q50), a rename alone also passes. The writer refuses, before
// any write: an event that is another transaction's or another database's, a
// construction intent after the create; a definition citing no event of its own
// transaction (none written yet, the create's construction intent, another
// transaction's committed event: unaudited_change), an insert's or a
// successor's; a successor of an event row (events are immutable).
void AuditedChanges(const Db& b, const NameTemplate& t, u16 role, std::size_t definitions) {
  MetadataChangeCodec(b);
  const auto path = b.Copy(b.bytes, "audited.db");
  Session s(b, path);
  Begin(*s.w, s.sink(), 2);  // no event at BEGIN: this transaction writes its own below
  auto file = ReadAll(path);
  const auto key = V7(After(b, file, 6), 0xd40001);
  const auto [intent_row, intent] = ConstructionIntentOf(b, file);
  // Refusals first, nothing written.
  {
    auto other = ChangeEventRow(b, file, 2, key, 1, [](auto& p) {
      p.origin_transaction_uuid = {UuidKind::transaction, TxId(3)};
      p.origin_local_transaction_id = 3;
    });
    InsertRefused(b, s, path, Request(2, {other}), CE::invalid_insert, "an event naming another transaction as its origin");
    auto foreign = ChangeEventRow(b, file, 2, key, 1, [](auto& p) { p.database_uuid = V7(kT + 2200003, 0x790004); });
    InsertRefused(b, s, path, Request(2, {foreign}), CE::invalid_insert, "an event of another database");
    auto late = intent_row;
    late.record.header.object_uuid = {UuidKind::object, V7(Ms(key), 0x790010)};
    late.record.header.row_uuid = {UuidKind::row, key};
    late.creator_transaction_uuid = {UuidKind::transaction, TxId(2)};
    late.creator_local_transaction_id = 2;
    InsertRefused(b, s, path, Request(2, {db::CatalogInsertRow{6, key, V7(Ms(key), 0x7a0010), late, std::nullopt}}),
                  CE::invalid_insert, "a construction intent written after the create");
    const auto bare = NamedAfter(b, file, t, role, After(b, file, role), 3600, 2, "w3b_no_event_object");
    InsertRefused(b, s, path, Request(2, bare.Rows()), CE::unaudited_change,
                  "a definition by a transaction that has written no event");
  }
  // The event and a named object whose definition cites it, in one request.
  const auto event_row = ChangeEventRow(b, file, 2, key, 1);
  auto named = NamedAfter(b, file, t, role, After(b, file, role), 3601, 2, "w3b_audited_object");
  named.definition.metadata.audit_uuid = event_row.metadata.record.header.object_uuid;
  // Its name rows' references resolve to it too (open verification requires a
  // name row's audit reference to resolve; the writer does not check it).
  named.vector.metadata.audit_uuid = named.entry.metadata.audit_uuid = event_row.metadata.record.header.object_uuid;
  auto request = Request(2, {event_row, named.definition, named.vector, named.entry});
  request.new_pages = PageIds(31);
  {
    const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), request);
    if (!result.ok()) std::cerr << "audited insert: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "the event and a named object citing it are inserted");
  }
  Commit(*s.w, s.sink(), 2);
  ExpectNamedVerification(b, path, definitions + 1, "an audited named object, committed", true, true);
  // A rename (name rows are data): committed, passes.
  Begin(s, 3);
  file = ReadAll(path);
  {
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), ScopeRename(b, t, file, 3, 9430, 4096, "orders_audited"));
    if (!result.ok()) std::cerr << "rename: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    // SB_NATIVE_NAME_ROW_V4 (Q157 = 1): the rename writes its own row only.
    // (Was: "the schema renamed, cascading", result.cascaded not empty.)
    Check(result.ok(), "the schema renamed");
  }
  Commit(*s.w, s.sink(), 3);
  ExpectNamedVerification(b, path, definitions + 1, "a rename (name rows are data), committed", true, true);
  // 4 (its event written at BEGIN): definitions citing another event refused.
  Begin(s, 4);
  file = ReadAll(path);
  auto next = NamedAfter(b, file, t, role, After(b, file, role), 3602, 4, "w3b_second_audited_object");
  {
    // Its path through the schema's new name.
    auto e = std::get<c::CatalogNameEntry>(*next.entry.name);
    const auto neighbour = NewestEntries(b, file).at(NameRowOf(b, file, [&](const c::CatalogNamePayload& p) {
      const auto* x = std::get_if<c::CatalogNameEntry>(&p);
      return x && x->name_entry_uuid.value == t.entry.name_entry_uuid.value;
    }, "the template's entry").row_uuid);
    next.entry.name = c::CatalogNamePayload{e};
  }
  {
    auto cites_create = next;
    cites_create.definition.metadata.audit_uuid = intent_row.audit_uuid;
    InsertRefused(b, s, path, Request(4, cites_create.Rows()), CE::unaudited_change, "a definition citing the create's construction intent");
    auto cites_other = next;
    cites_other.definition.metadata.audit_uuid = event_row.metadata.record.header.object_uuid;
    InsertRefused(b, s, path, Request(4, cites_other.Rows()), CE::unaudited_change,
                  "a definition citing another transaction's committed event");
  }
  {
    // Successors: tx 2's definition, citing tx 2's event; tx 2's event row.
    RoleScope scope(b, role);
    const auto rel = ReadRelation(b, file);
    auto r = Successor(b, rel, named.definition.row_uuid, named.definition.version_uuid, 4, VersionId(9440));
    r.metadata.audit_uuid = event_row.metadata.record.header.object_uuid;
    const auto before = ReadAll(path);
    const auto refused = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), r);
    Check(refused.error == CE::unaudited_change && !refused.attempted && ReadAll(path) == before,
          "a successor citing another transaction's event: unaudited_change, nothing written");
  }
  {
    RoleScope scope(b, 6);
    const auto rel = ReadRelation(b, file);
    auto r = Successor(b, rel, event_row.row_uuid, event_row.version_uuid, 4, VersionId(9441));
    r.metadata.audit_uuid = event_row.metadata.record.header.object_uuid;
    const auto before = ReadAll(path);
    const auto refused = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), r);
    Check(refused.error == CE::invalid_successor && !refused.attempted && ReadAll(path) == before,
          "a successor of an event row (immutable): invalid_successor, nothing written");
  }
  {
    auto r = Request(4, next.Rows());
    r.new_pages = PageIds(32);
    const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), r);
    if (!result.ok()) std::cerr << "own event: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok(), "a definition citing its transaction's event (written at BEGIN) is inserted");
  }
  Commit(*s.w, s.sink(), 4);
  ExpectNamedVerification(b, path, definitions + 2, "a second audited named object, committed", true, true);
  std::cout << b.name << " audited changes page_size=" << b.size << ": audited inserts and a rename pass full; unaudited definitions refused at write\n";
  fs::remove(path);
}

void NameSuccessors(const Db& b, const NameTemplate& t, u16 role, std::size_t definitions) {
  const auto path = b.Copy(b.bytes, "successors.db");
  Session s(b, path);
  Begin(s, 2);
  const auto file = ReadAll(path);
  const auto named = NamedAfter(b, file, t, role, After(b, file, role), 1, 2, "w3b_renamed");
  if (!InsertOracle(b, file, Request(2, named.Rows()))) {
    std::cout << b.name << " successors page_size=" << b.size << " no room (W3b-3)\n";
    fs::remove(path);
    return;
  }
  ExpectInsert(b, s, path, Request(2, named.Rows()), "a named object to rename");
  Commit(*s.w, s.sink(), 2);
  const auto entry_of = [&](const std::string& text) {
    auto e = Keyed(std::get<c::CatalogNameEntry>(*named.entry.name), t, text);
    return c::CatalogNamePayload{e};
  };
  // A rename: the old version's cells stamped, the new version's added.
  Begin(s, 3);
  const auto renamed = NameSuccessor(named.entry, named.entry.version_uuid, 3, VersionId(9001), entry_of("w3b_renamed_v2"), false);
  if (!ExpectNameSuccessor(b, s, path, renamed, "a renamed entry by a transaction in progress")) {
    Rollback(*s.w, s.sink(), 3);
    fs::remove(path);
    return;
  }
  {
    RoleScope a(b, 2);
    PeekSees(b, path, named.entry.row_uuid, named.entry.version_uuid, "the old name while the rename is in progress");
  }
  Commit(*s.w, s.sink(), 3);
  {
    RoleScope a(b, 2);
    PeekSees(b, path, named.entry.row_uuid, VersionId(9001), "the new name, committed");
  }
  ExpectNamedVerification(b, path, definitions + 1, "a renamed entry, committed");
  // A rename to a name another object holds in the scope: duplicate_name.
  Begin(s, 4);
  Refused(b, s, path, NameSuccessor(AsRow(renamed), VersionId(9001), 4, VersionId(9002), entry_of(t.entry.raw_name_text), false),
          CE::duplicate_name, "a rename onto the template's name");
  // A rename rolled back: its stamp stays on the visible version's cells; the
  // engine admits a stamp from a transaction that did not commit.
  const bool rolled = ExpectNameSuccessor(b, s, path, NameSuccessor(AsRow(renamed), VersionId(9001), 4, VersionId(9003), entry_of("w3b_renamed_v3"), false),
                                          "a rename then rolled back");
  Rollback(*s.w, s.sink(), 4);
  (void)rolled;
  {
    RoleScope a(b, 2);
    PeekSees(b, path, named.entry.row_uuid, VersionId(9001), "the committed name after a rolled-back rename");
  }
  ExpectNamedVerification(b, path, definitions + 1, "a rolled-back rename");
  Begin(s, 5);
  // (N4a refused renaming a name other names' paths run through; N4b
  // cascades it: NameCascade.)
  // A drop: the definition, the vector and the entry retired together; the
  // entry's and vector's cells stamped, no new cells.
  // SB_NATIVE_NAME_DROP_CASCADE (owner Q249, 2026-11-16: "dropping an object
  // automatically drops all its name rows"): the definition's drop writes the
  // vector's and the entry's drop versions in the same write (dependent
  // identities, after the comments: there are none). Dropping the entry or
  // the vector alone is refused, object_last_name (owner Q227). (Was: the
  // entry, the vector and the definition dropped by three requests.)
  {
    auto e = std::get<c::CatalogNameEntry>(*renamed.name);
    e.lifecycle_state = c::CatalogNameLifecycle::dropped;
    e.dropped_transaction_uuid = scratchbird::core::platform::TypedUuid{UuidKind::transaction, TxId(5)};
    auto entry_drop = NameSuccessor(AsRow(renamed), VersionId(9001), 5, VersionId(9004), c::CatalogNamePayload{e}, true);
    Refused(b, s, path, entry_drop, CE::object_last_name, "the object's only name dropped alone (Q227)");
    auto v = std::get<c::CatalogNameVector>(*named.vector.name);
    v.lifecycle_state = c::CatalogNameLifecycle::dropped;
    Refused(b, s, path, NameSuccessor(named.vector, named.vector.version_uuid, 5, VersionId(9005), c::CatalogNamePayload{v}, true),
            CE::object_last_name, "the object's vector dropped alone (Q227)");
    RoleScope a(b, role);
    const auto rel = ReadRelation(b, ReadAll(path));
    auto drop = Successor(b, rel, named.definition.row_uuid, named.definition.version_uuid, 5, VersionId(9006), true);
    for (unsigned i = 0; i < 4; ++i) drop.dependent_versions.push_back(V7(kT + 3800000 + i, 0x6c0000 + i));
    for (unsigned i = 0; i < 8; ++i) drop.new_pages.push_back({V7(kT + 3810000 + i, 0x6d0000 + i), V7(kT + 3810000 + i, 0x6e0000 + i)});
    const auto result = db::WriteCatalogSuccessorVersion(s.sink(), GrowingBinding(b), drop);
    if (!result.ok()) std::cerr << "the definition dropped: " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.ok() && result.dependents.size() == 2 &&
              result.dependents[0].first == std::min(named.vector.row_uuid, named.entry.row_uuid) &&
              result.dependents[1].first == std::max(named.vector.row_uuid, named.entry.row_uuid),
          "the definition dropped, with its vector and entry (row-UUID order, Q249)");
    RoleScope names(b, 2);
    PeekSees(b, path, named.entry.row_uuid, VersionId(9001), "the entry while its drop is in progress");
  }
  Commit(*s.w, s.sink(), 5);
  ExpectNamedVerification(b, path, definitions, "a dropped named object", true);
  fs::remove(path);
  std::cout << b.name << " name successors page_size=" << b.size << '\n';
}

// ---- A rename onto a new base leaf -------------------------------------------------------
// step4: the names relation's layout changed (three more names for the
// comments relation's index rows), and no page size happened any longer to
// leave every names leaf too full for the rename above (the baseline reached it
// at 16 KiB). Here the case is forced: the renaming transaction first inserts
// short-named objects until no reached leaf of the names relation has room for
// the renamed entry (its new name is longer than theirs), then renames: the
// version goes on a new base leaf, its envelope binding that page and slot.
// step4-open3: the fillers stop on the base leaves alone (a reached base leaf
// with room for the version), not on the oracle's whole placement: at 8 KiB a
// name-tree leaf the version's cells reach fills before the base leaves do, so
// the old stop (the whole in-place placement) ended the fillers there and the
// writer split that tree leaf instead, which was reported "not checked". The
// rename now has page identities to spare, and the oracle models the tree
// splits its cells cause (OracleTree, as the inserts'), so every page size is
// checked: the new base leaf, any split tree pages, the allocation records,
// the writes page by page (ExpectNameSuccessor), the old name while the rename
// is in progress, the new one committed, full startup verification. Then the
// rename again on copies of the file before it, failing each of its writes in
// turn (a crash at that point): the database verifies with the old name, any
// split left unfinished is survived, and a rename by the next transaction
// succeeds, completes any unfinished split, commits and verifies.
std::vector<db::CatalogNewPageIdentity> NewLeafRenamePages(unsigned seed) {
  std::vector<db::CatalogNewPageIdentity> out;
  for (unsigned i = 0; i < 8; ++i)
    out.push_back({V7(kT + 2700000 + 100 * u64{seed} + i, 0x6a0000 + seed), V7(kT + 2700000 + 100 * u64{seed} + i, 0x6b0000 + seed)});
  return out;
}
void NameSuccessorOnNewLeaf(const Db& b, const NameTemplate& t, u16 role, std::size_t definitions) {
  const auto path = b.Copy(b.bytes, "successor-new-leaf.db");
  Session s(b, path);
  Begin(s, 2);
  auto file = ReadAll(path);
  const auto named = NamedAfter(b, file, t, role, After(b, file, role), 700, 2, "w3b_moved");
  auto first = Request(2, named.Rows());
  first.new_pages = PageIds(700);
  first.new_pages.push_back(PageIds(701).front());
  ExpectGrowingInsert(b, s.sink(), path, first, "a named object to rename onto a new leaf");
  Commit(*s.w, s.sink(), 2);
  // SB_NATIVE_NAME_ROW_V4: the new name is 500 characters (within the
  // profile's 512 scalars), so the renamed row still outgrows the fillers'
  // room within the filler bound now that a row stores its name once; from
  // 32 KiB its 490 tail characters are four-byte scalars (1,970 octets, under
  // the 32 KiB tree-cell cap), as the base leaves there keep more room. (Was:
  // 110 ASCII characters, stored about five times in a version 3 row.)
  std::string tail;
  for (unsigned i = 0; i < 490; ++i) tail += b.size >= 32768 ? "\xf0\x9f\x98\x80" : "x";
  auto e = Keyed(std::get<c::CatalogNameEntry>(*named.entry.name), t, "w3b_moved_" + tail);
  auto renamed = NameSuccessor(named.entry, named.entry.version_uuid, 3, VersionId(9101), c::CatalogNamePayload{e}, false);
  renamed.new_pages = NewLeafRenamePages(0);
  const auto base_room = [&](std::span<const byte> f) {
    bool room = false;
    const auto in_place = NameSuccessorOracle(b, f, renamed, {}, &room);
    return std::pair{room, in_place.has_value()};
  };
  Begin(s, 3);
  unsigned fillers = 0;
  bool tree_first = false;
  for (unsigned k = 1; k <= 400 && base_room(ReadAll(path)).first; ++k) {
    file = ReadAll(path);
    if (!tree_first && !base_room(file).second) {
      tree_first = true;
      std::cout << b.name << " name successor on a new leaf page_size=" << b.size << " after " << fillers
                << " fillers: a base leaf has room but a tree leaf the version's cells reach is full (a split)\n";
    }
    const auto filler = NamedAfter(b, file, t, role, After(b, file, role), 700 + k, 3, "w3b_f" + std::to_string(k));
    auto r = Request(3, filler.Rows());
    r.new_pages = PageIds(800 + k);
    r.new_pages.push_back(PageIds(1300 + k).front());
    ExpectGrowingInsert(b, s.sink(), path, r, "a filler named object " + std::to_string(k));
    ++fillers;
  }
  Check(!base_room(ReadAll(path)).first, "the fillers leave no reached base leaf with room for the renamed entry");
  // No reached leaf has room: ExpectNameSuccessor takes its new-pages branch
  // (the oracle on the pages the writer allocated, their allocation records).
  const auto pre = ReadAll(path);
  std::size_t split_pages = 0;
  Check(ExpectNameSuccessor(b, s, path, renamed, "a renamed entry by a transaction in progress", &split_pages),
        "the rename goes on a new base leaf");
  {
    RoleScope a(b, 2);
    PeekSees(b, path, named.entry.row_uuid, named.entry.version_uuid, "the old name while the rename on a new leaf is in progress");
  }
  Commit(*s.w, s.sink(), 3);
  {
    RoleScope a(b, 2);
    PeekSees(b, path, named.entry.row_uuid, VersionId(9101), "the new name on its new leaf, committed");
  }
  ExpectNamedVerification(b, path, definitions + 1 + fillers, "a rename on a new base leaf, committed", false, true);
  std::cout << b.name << " name successor on a new leaf page_size=" << b.size << " after " << fillers << " fillers, "
            << split_pages << " tree pages added by splits\n";
  fs::remove(path);

  // step4-open3: the rename on copies of the file before it, failing each
  // write in turn. On restart the fillers' transaction (3) is dead, as is the
  // failed rename's (4): only the named object (2) is committed.
  const auto unlisted = [&](std::span<const byte> f) {
    RoleScope a(b, 2);
    return std::max({UnlistedLevel(b, f, NameRootPage(b, f, 22)), UnlistedLevel(b, f, NameRootPage(b, f, 23)),
                     UnlistedLevel(b, f, HeadPage(b, f))});
  };
  unsigned failures = 0, unfinished = 0;
  for (u32 w = 1; w <= 64; ++w) {
    const auto copy = b.Copy(pre, "successor-new-leaf-crash.db");
    Session c(b, copy);  // restart: transaction 3 was in progress, now dead
    Begin(c, 4);
    auto r = NameSuccessor(named.entry, named.entry.version_uuid, 4, VersionId(9102), c::CatalogNamePayload{e}, false);
    r.new_pages = NewLeafRenamePages(w);
    KindFaultSink sink(c.sink(), KindFaultSink::Kind::write, w);
    const auto result = db::WriteCatalogSuccessorVersion(sink, GrowingBinding(b), r);
    if (result.ok()) {
      fs::remove(copy);
      break;
    }
    ++failures;
    const std::string at = "after failed rename write " + std::to_string(w);
    Check(result.error == CE::write_failed && result.attempted, at + ": write_failed");
    Rollback(*c.w, c.sink(), 4);
    if (unlisted(ReadAll(copy)) >= 0) ++unfinished;
    {
      RoleScope a(b, 2);
      PeekSees(b, copy, named.entry.row_uuid, named.entry.version_uuid, at + ": the old name");
    }
    ExpectNamedVerification(b, copy, definitions + 1, at, false, true);
    Begin(c, 5);
    auto next = NameSuccessor(named.entry, named.entry.version_uuid, 5, VersionId(9103), c::CatalogNamePayload{e}, false);
    next.new_pages = NewLeafRenamePages(100 + w);
    const auto done = db::WriteCatalogSuccessorVersion(c.sink(), GrowingBinding(b), next);
    if (!done.ok()) std::cerr << at << ": " << db::CatalogVersionWriteErrorName(done.error) << '\n';
    Check(done.ok(), at + ": the rename by the next transaction succeeds");
    Commit(*c.w, c.sink(), 5);
    const auto now = ReadAll(copy);
    // A tree the next rename adds a cell to has its unfinished split completed:
    // both name trees; the row-UUID tree only when the rename needed a new
    // base leaf (the failed rename's new leaf, reached through the page its
    // unfinished split added, may have room for it: then the row-UUID tree is
    // not written and its split stays unfinished, which readers follow).
    {
      RoleScope a(b, 2);
      Check(UnlistedLevel(b, now, NameRootPage(b, now, 22)) < 0 && UnlistedLevel(b, now, NameRootPage(b, now, 23)) < 0,
            at + ": the next rename completes any unfinished split of the name trees");
      if (!done.allocated_pages.empty())
        Check(UnlistedLevel(b, now, HeadPage(b, now)) < 0, at + ": the next rename on a new base leaf completes the row-UUID tree");
      PeekSees(b, copy, named.entry.row_uuid, VersionId(9103), at + ": the next rename, committed");
    }
    ExpectNamedVerification(b, copy, definitions + 1, at + ", the next rename committed", false, true);
    if (unlisted(now) >= 0) {
      // The row-UUID tree's split still unfinished: the next insert of a row
      // (whose first version gets a row-UUID cell) completes it.
      Begin(c, 6);
      const auto f = ReadAll(copy);
      const auto more = NamedAfter(b, f, t, role, After(b, f, role), 2900 + w, 6, "w3b_after_crash_" + std::to_string(w));
      auto insert = Request(6, more.Rows());
      insert.new_pages = NewLeafRenamePages(200 + w);
      const auto added = db::WriteCatalogInsertVersions(c.sink(), GrowingBinding(b), insert);
      if (!added.ok()) std::cerr << at << " insert: " << db::CatalogVersionWriteErrorName(added.error) << '\n';
      Check(added.ok(), at + ": a named object inserted by the next transaction");
      Commit(*c.w, c.sink(), 6);
      Check(unlisted(ReadAll(copy)) < 0, at + ": the next insert completes the row-UUID tree's unfinished split");
      ExpectNamedVerification(b, copy, definitions + 2, at + ", a named object after it committed", false, true);
    }
    fs::remove(copy);
  }
  Check(failures > 0, "the rename on a new leaf has failure points");
  std::cout << b.name << " name successor on a new leaf crashes page_size=" << b.size << " failure points " << failures
            << ", " << unfinished << " leaving a split unfinished\n";
}

// ---- Collisions ---------------------------------------------------------------------------
std::string Upper(std::string text) {
  for (auto& ch : text)
    if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
  return text;
}
// SB_CATALOG_IDENTIFIER_CASE_FOLD (owner Q177, 2026-11-14): `named` with its
// default name quoted (double quote), keyed under the template's profile.
Named Quoted(Named named, const NameTemplate& t) {
  auto& e = std::get<c::CatalogNameEntry>(*named.entry.name);
  const std::string text = e.raw_name_text;
  e.was_quoted = e.requires_exact_match = true;
  e.quote_style = c::CatalogNameQuoteStyle::double_quote;
  const c::CatalogIdentifierKeyRequest request{&t.identifier, text, true, c::CatalogNameQuoteStyle::double_quote, true};
  std::vector<byte> backing(2 * text.size() + 2);
  const auto derived = c::DeriveCatalogIdentifierLookupKeysInto(request, backing);
  Check(derived.ok(), "Q177: a quoted name's keys derive under the database's profile");
  // SB_NATIVE_NAME_ROW_V4: nothing derived is stored. (Was: both lanes.)
  return named;
}
void NameCollisions(const Db& b, const NameTemplate& t, u16 role, bool room) {
  const auto path = b.Copy(b.bytes, "collisions.db");
  Session s(b, path);
  Begin(s, 2);
  Begin(s, 3);
  const auto file = ReadAll(path);
  const auto ms = After(b, file, role);
  // The template's own name, in its scope: a committed holder.
  RefusedGrowing(b, s, path, Request(2, NamedAfter(b, file, t, role, ms, 1, 2, t.entry.raw_name_text).EntryFirst()),
                CE::duplicate_name, "the name a committed object holds");
  const auto upper = Upper(t.entry.raw_name_text);
  // SB_NATIVE_NAME_ROW_V4: the derived normalized lanes. (Was: the stored ones.)
  const bool folds = c::DeriveCatalogNameEntryKeys(t.identifier, c::BorrowCatalogNameEntry(Keyed(t.entry, t, upper))).normalized.String() ==
                     c::DeriveCatalogNameEntryKeys(t.identifier, c::BorrowCatalogNameEntry(t.entry)).normalized.String();
  if (folds && upper != t.entry.raw_name_text)
    RefusedGrowing(b, s, path, Request(2, NamedAfter(b, file, t, role, ms, 2, 2, upper).EntryFirst()), CE::duplicate_name,
                  "the same name in another case (the profile folds it)");
  // Q177/Q181 (owner 2026-11-14, SB_CATALOG_IDENTIFIER_CASE_FOLD): under the
  // default pack's profile (double quotes admitted, quoted names keep their
  // case, one shared key lane) a quoted name spelled as the template's
  // unquoted name folded is the same name. (Was: the pack's profile admitted
  // no quote style, so no quoted name could be keyed at all.)
  const bool quotes = (t.identifier.quote_styles & 1) != 0 && t.identifier.quoted_preserves_case;
  // SB_ENGINE_NAME_BYTES_EXACT (2026-12-17): `folds` is false for every profile now (the engine folds nothing), so the two
  // fold cases above and below no longer run; the parser checks them (SB_PARSER_NAME_CREATE_CONFLICT).
  if (quotes && folds && upper != t.entry.raw_name_text)
    RefusedGrowing(b, s, path, Request(2, Quoted(NamedAfter(b, file, t, role, ms, 10, 2, upper), t).EntryFirst()),
                  CE::duplicate_name, "Q181: a quoted name equal to the template's name folded collides with it");
  if (!room) {
    std::cout << b.name << " name collisions page_size=" << b.size << " committed holder only (no room)\n";
    fs::remove(path);
    return;
  }
  // Two entries of one request, one key.
  {
    auto first = NamedAfter(b, file, t, role, ms, 3, 2, "w3b_twice");
    auto second = NamedAfter(b, file, t, role, ms, 4, 2, "w3b_twice");
    auto rows = first.Rows();
    for (const auto& r : second.Rows()) rows.push_back(r);
    const auto before = ReadAll(path);
    // SB_NATIVE_NAME_ROW_V4: name rows are smaller, so the create packs the
    // names relation's leaves differently and the second vector may need a new
    // leaf; page identities and a growing binding keep room out of what this
    // case decides. (Was: Insert with no new_pages; the leaf had room by
    // chance of the version 3 row sizes.)
    auto request = Request(2, rows);
    request.new_pages = PageIds(9);
    const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), request);
    if (result.error != CE::duplicate_name || result.failed_row != 5u)
      std::cerr << "twice: " << db::CatalogVersionWriteErrorName(result.error) << " row " << (result.failed_row ? int(*result.failed_row) : -1) << '\n';
    Check(result.error == CE::duplicate_name && result.failed_row == 5u && result.writes == 0 && ReadAll(path) == before,
          "two entries of one request with one key: the second refused duplicate_name");
  }
  // Q177 (owner 2026-11-14), the owner's example at the writer, in one
  // request each, with no write: the request is refused at the third object's
  // entry (row 8), so the first two coexist.
  if (quotes) {
    const auto three = [&](const Named& x, const Named& y, const Named& z, const char* what) {
      auto rows = x.Rows();
      for (const auto& r : y.Rows()) rows.push_back(r);
      for (const auto& r : z.Rows()) rows.push_back(r);
      const auto before = ReadAll(path);
      // SB_NATIVE_NAME_ROW_V4: page identities and a growing binding keep the
      // names relation's room out of it (as above). (Was: Insert, no new_pages.)
      auto request = Request(2, rows);
      request.new_pages = PageIds(9);
      const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), request);
      if (result.error != CE::duplicate_name || result.failed_row != 8u)
        std::cerr << what << ": got " << db::CatalogVersionWriteErrorName(result.error) << " row " << (result.failed_row ? static_cast<long long>(*result.failed_row) : -1) << '\n';
      Check(result.error == CE::duplicate_name && result.failed_row == 8u && result.writes == 0 && ReadAll(path) == before,
            what);
    };
    // SB_ENGINE_NAME_BYTES_EXACT (owner 2026-12-17, Q2/Q4): the case rules of Q177-Q182 are the PARSER's (SBsql checks them
    // before a create: sbsql_name_resolution_test, SB_PARSER_NAME_CREATE_CONFLICT). The engine keys names by their bytes as
    // given: names differing only in case coexist, quoted or not, and only the same bytes collide (the quoted flag is not
    // in the key). OLD (the engine applied the SBsql fold):
    //   three(Quoted "W3B_CASE", Quoted "W3b_Case", w3b_case): "unquoted w3b_case collides with \"W3B_CASE\""
    //   three(w3b_hello, Quoted "W3b_Hello", W3B_HELLO): "unquoted W3B_HELLO is w3b_hello"
    //   three(w3b_\u00c9, w3b_\u00e9, W3B_\u00c9): "W3B_\u00c9 is w3b_\u00c9 (ASCII fold only)"
    three(Quoted(NamedAfter(b, file, t, role, ms, 11, 2, "W3B_CASE"), t),
          Quoted(NamedAfter(b, file, t, role, ms, 12, 2, "W3b_Case"), t), NamedAfter(b, file, t, role, ms, 13, 2, "W3B_CASE"),
          "engine: quoted W3B_CASE and W3b_Case coexist; an unquoted W3B_CASE (same bytes) collides with the quoted one");
    three(NamedAfter(b, file, t, role, ms, 14, 2, "w3b_hello"), NamedAfter(b, file, t, role, ms, 15, 2, "W3B_HELLO"),
          Quoted(NamedAfter(b, file, t, role, ms, 16, 2, "w3b_hello"), t),
          "engine: unquoted w3b_hello and W3B_HELLO coexist (foo / FOO are two keys); a quoted w3b_hello is the same bytes");
    three(NamedAfter(b, file, t, role, ms, 17, 2, "w3b_\xc3\x89"), NamedAfter(b, file, t, role, ms, 18, 2, "w3b_\xc3\xa9"),
          NamedAfter(b, file, t, role, ms, 19, 2, "w3b_\xc3\x89"),
          "engine: w3b_\u00c9 and w3b_\u00e9 coexist; only the same bytes collide");
    three(NamedAfter(b, file, t, role, ms, 20, 2, "w3bCamelCase"), NamedAfter(b, file, t, role, ms, 21, 2, "W3BCAMELCASE"),
          NamedAfter(b, file, t, role, ms, 22, 2, "w3bCamelCase"),
          "engine: a camelCase name is keyed as written; its upper-case spelling is another name");
  }
  // A name another transaction in progress holds.
  const auto x = NamedAfter(b, file, t, role, ms, 5, 2, "w3b_contended");
  ExpectInsert(b, s, path, Request(2, x.Rows()), "a name inserted by transaction 2, in progress");
  const auto conflict = [&](u64 n, const Named& named, u64 blocker, std::string_view label) {
    const auto before = ReadAll(path);
    // SB_NATIVE_NAME_ROW_V4: page identities and a growing binding keep the
    // names relation's room out of it (smaller rows pack the create's leaves
    // differently). (Was: Insert, no new_pages.)
    auto request = Request(n, named.Rows());
    request.new_pages = PageIds(9);
    const auto result = db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), request);
    if (result.error != CE::write_conflict) std::cerr << label << ": got " << db::CatalogVersionWriteErrorName(result.error) << '\n';
    Check(result.error == CE::write_conflict && result.blocker_order == blocker && result.failed_row == 2u &&
              result.writes == 0 && ReadAll(path) == before,
          std::string(label) + ": write_conflict naming the holder, with no write");
  };
  conflict(3, NamedAfter(b, ReadAll(path), t, role, ms, 6, 3, "w3b_contended"), 2,
           "the name of transaction 2's insert in progress");
  RefusedGrowing(b, s, path, Request(2, NamedAfter(b, ReadAll(path), t, role, ms, 7, 2, "w3b_contended").Rows()),
                CE::duplicate_name, "a name this transaction already inserted");
  Rollback(*s.w, s.sink(), 2);
  const auto y = NamedAfter(b, ReadAll(path), t, role, ms, 8, 3, "w3b_contended");
  // 3c: with the larger names relation (agent config objects, longer agent
  // names), the rolled-back rows can leave this leaf full at 16 KiB; then the
  // insert takes new pages.
  ExpectInsertOrGrow(b, s, path, Request(3, y.Rows()), "the name, once its holder rolled back", 5);
  Begin(s, 4);
  const auto z = NamedAfter(b, ReadAll(path), t, role, ms, 9, 4, "w3b_contended");
  conflict(4, z, 3, "the name of transaction 3's insert in progress");
  Commit(*s.w, s.sink(), 3);
  RefusedGrowing(b, s, path, Request(4, z.Rows()), CE::duplicate_name, "a name a committed transaction inserted");
  Rollback(*s.w, s.sink(), 4);
  std::cout << b.name << " name collisions page_size=" << b.size << " folds=" << folds << '\n';
  fs::remove(path);
}

// SB_WRITER_SCOPE_ONLY (owner 2026-12-18, Q3 = 1): the writer's holders are indexed by scope alone and compared by their raw
// bytes; the identifier profile an entry is bound to is parser data (Q1 = 1) and decides nothing. A second identifier and
// dialect profile is written in the definition relation, then names under the two profiles in ONE scope:
//   foo (profile A) then FOO (profile B): both write (two names to the engine);
//   foo (profile A) then foo (profile B): duplicate_name (the same bytes).
// OLD (before 2026-12-18): the entry under profile B was refused invalid_catalog, because the holder under profile A could
// not be derived under B (the index was keyed by (scope, profile)).
void TwoProfiles(const Db& b, const NameTemplate& t, u16 role) {
  if (role != 5) {
    std::cout << b.name << " two profiles page_size=" << b.size << ": skipped (profiles live in role 5, definitions in " << role << ")\n";
    return;
  }
  const auto path = b.Copy(b.bytes, "two-profiles.db");
  Session s(b, path);
  const u64 n = 2;
  Begin(s, n);
  const auto file = ReadAll(path);
  const auto ms = After(b, file, role);
  // The template's dialect profile, decoded from the definition relation.
  std::optional<c::CatalogNamingDialectProfile> dialect_a;
  {
    RoleScope scope(b, 5);
    const auto rel = ReadRelation(b, file);
    for (const auto& l : rel.leaves)
      for (const auto& [version, m] : l.metadata)
        if (m.record.header.object_uuid.value == t.entry.dialect_profile_uuid.value)
          if (auto decoded = c::DecodeCatalogNamingDialectProfile(m.record.payload); decoded.ok()) dialect_a = *decoded.record;
  }
  Check(dialect_a.has_value(), "two profiles: the template's dialect profile decodes");
  if (!dialect_a) return;
  // Profile B: the template's identifier profile and dialect profile, as new objects created by transaction 2.
  auto ident_obj = NamedAfter(b, file, t, role, ms, 31, n, "w3b_profile_b_identifier");
  auto dialect_obj = NamedAfter(b, file, t, role, ms, 32, n, "w3b_profile_b_dialect");
  auto identifier_b = t.identifier;
  auto& im = ident_obj.definition.metadata;
  identifier_b.profile_uuid = im.record.header.object_uuid.value;
  identifier_b.generation = im.definition_version;
  identifier_b.origin_transaction_uuid = im.creator_transaction_uuid;
  identifier_b.origin_local_transaction_id = im.creator_local_transaction_id;
  std::vector<byte> ib(4096);
  const auto ie = c::EncodeCatalogIdentifierProfileInto(identifier_b, ib);
  Check(ie.ok(), "two profiles: profile B's identifier profile encodes");
  im.record.header.kind = c::CatalogRecordKind::config_profile;
  im.object_subtype = scratchbird::core::catalog::CatalogObjectSubtype::identifier_resolution_profile;
  im.record.payload.assign(reinterpret_cast<const char*>(ie.bytes.data()), ie.bytes.size());
  auto dialect_b = *dialect_a;
  auto& dm = dialect_obj.definition.metadata;
  dialect_b.profile_uuid = dm.record.header.object_uuid.value;
  dialect_b.identifier_profile_uuid = identifier_b.profile_uuid;
  dialect_b.identifier_profile_generation = identifier_b.generation;
  dialect_b.generation = dm.definition_version;
  dialect_b.origin_transaction_uuid = dialect_b.creating_transaction_uuid = dm.creator_transaction_uuid;
  dialect_b.origin_local_transaction_id = dialect_b.creating_local_transaction_id = dm.creator_local_transaction_id;
  std::vector<byte> db_(4096);
  const auto de = c::EncodeCatalogNamingDialectProfileInto(dialect_b, db_);
  Check(de.ok(), "two profiles: profile B's dialect profile encodes");
  dm.record.header.kind = c::CatalogRecordKind::config_profile;
  dm.object_subtype = scratchbird::core::catalog::CatalogObjectSubtype::naming_dialect_profile;
  dm.record.payload.assign(reinterpret_cast<const char*>(de.bytes.data()), de.bytes.size());
  Check(c::CatalogIdentifierProfileMatchesMetadata(c::BorrowCatalogMetadataVersion(im)) &&
            c::CatalogNamingDialectProfileMatchesMetadata(c::BorrowCatalogMetadataVersion(dm)),
        "two profiles: profile B's definitions match their metadata");
  const auto write = [&](std::vector<db::CatalogInsertRow> rows, unsigned seed) {
    auto r = Request(n, std::move(rows));
    r.new_pages = PageIds(seed);
    return db::WriteCatalogInsertVersions(s.sink(), GrowingBinding(b), r);
  };
  {
    auto rows = ident_obj.Rows();
    for (const auto& r : dialect_obj.Rows()) rows.push_back(r);
    const auto added = write(rows, 41);
    if (!added.ok()) std::cerr << "two profiles: profile B: " << db::CatalogVersionWriteErrorName(added.error) << '\n';
    Check(added.ok(), "two profiles: profile B (an identifier and a dialect profile) is written by transaction 2");
  }
  const auto under_b = [&](Named named) {
    auto e = std::get<c::CatalogNameEntry>(*named.entry.name);
    e.identifier_profile_uuid.value = identifier_b.profile_uuid;
    e.dialect_profile_uuid.value = dialect_b.profile_uuid;
    named.entry.name = c::CatalogNamePayload{e};
    return named;
  };
  const auto now = ReadAll(path);
  const auto foo_a = NamedAfter(b, now, t, role, ms, 33, n, "w3bTwoFoo");
  const auto foo_upper_b = under_b(NamedAfter(b, now, t, role, ms, 34, n, "W3BTWOFOO"));
  const auto foo_b = under_b(NamedAfter(b, now, t, role, ms, 35, n, "w3bTwoFoo"));
  {
    const auto a = write(foo_a.Rows(), 42);
    if (!a.ok()) std::cerr << "two profiles: foo under A: " << db::CatalogVersionWriteErrorName(a.error) << '\n';
    Check(a.ok(), "two profiles: w3bTwoFoo under profile A writes");
    const auto upper = write(foo_upper_b.Rows(), 43);
    if (!upper.ok()) std::cerr << "two profiles: FOO under B: " << db::CatalogVersionWriteErrorName(upper.error) << '\n';
    Check(upper.ok(), "two profiles: W3BTWOFOO under profile B in the same scope writes too (foo / FOO are two names; was "
                      "invalid_catalog: the holder under A was not derived under B)");
  }
  RefusedGrowing(b, s, path, Request(n, foo_b.EntryFirst()), CE::duplicate_name,
                 "two profiles: w3bTwoFoo under profile B, beside w3bTwoFoo under A in the same scope (same bytes)");
  Commit(*s.w, s.sink(), n);
  std::cout << b.name << " two profiles page_size=" << b.size << ": foo/FOO under two profiles write, foo/foo refused\n";
  fs::remove(path);
}

// ---- Refusals before any write -------------------------------------------------------------
void NameRefusals(const Db& b, const NameTemplate& t, u16 role) {
  const auto path = b.Copy(b.bytes, "name-refusals.db");
  Session s(b, path);
  const u64 n = 2;
  Begin(s, n);
  const auto file = ReadAll(path);
  const auto ms = After(b, file, role);
  const auto good = NamedAfter(b, file, t, role, ms, 1, n, "w3b_refused");
  const auto entry = [&](auto change, CE error, std::string_view label) {
    auto named = good;
    auto e = std::get<c::CatalogNameEntry>(*named.entry.name);
    change(e, named);
    named.entry.name = c::CatalogNamePayload{e};
    InsertRefused(b, s, path, Request(n, named.EntryFirst()), error, label);
  };
  // SB_NATIVE_NAME_ROW_V4 (owner Q147 = 1): a row stores no key or display
  // to forge; what the profile refuses is the text or its quoting. (Was: "a
  // normalized key the profile does not derive" and "a display name the
  // profile does not derive", both invalid_name.)
  // Part B S6 (owner 2026-11-22/23): the profile's maximum_identifier_length is not enforced; the refusals are the engine's text
  // rule, one code each. Was: entry(513 x 'n', CE::invalid_name, "a raw text the profile does not admit (513 scalars, past the
  // profile's 512)"): a 513-character name now WRITES (checked in the S6 admission test, native_name_admission).
  entry([](auto& e, auto&) { e.raw_name_text = std::string(c::kCatalogNameCapacityBytes + 1, 'n'); }, CE::name_too_long,
        "S6: a raw text over the engine capacity (4097 bytes)");
  entry([](auto& e, auto&) { e.raw_name_text = std::string("n\0n", 3); }, CE::name_contains_nul, "S6: a raw text with a NUL byte");
  entry([](auto& e, auto&) { e.raw_name_text = std::string("\xC3\x28", 2); }, CE::name_invalid_utf8, "S6: a raw text that is not UTF-8");
  // SB_ENGINE_NAME_BYTES_EXACT (owner 2026-12-17, Q1 = 1): the quote fields are parser data the engine ignores, so a quote
  // style the profile does not list is no refusal (the lanes admit it: catalog_identifier_profile_test). OLD:
  //   entry(was_quoted = requires_exact_match = true, quote_style = backtick, CE::invalid_name,
  //         "a quote style the profile does not admit");
  entry([](auto& e, auto&) { e.dialect_profile_uuid.value = V7(1, 2); }, CE::invalid_name, "an unknown dialect profile");
  entry([](auto& e, auto&) { e.identifier_profile_uuid.value = V7(1, 3); }, CE::invalid_name,
        "an identifier profile the dialect profile does not name");
  entry([](auto& e, auto&) { e.case_fold_profile_uuid = scratchbird::core::platform::TypedUuid{UuidKind::object, V7(1, 4)}; }, CE::invalid_name,
        "a case-fold supplement");
  // SB_NATIVE_NAME_PATH since SB_NATIVE_NAME_ROW_V4 (owner Q157 = 1): the
  // path must walk; a scope with no name is refused. (Was: four stored-path
  // forgeries - a wrong last component, a component above the scope, a count
  // one too many, no stored path - each invalid_name; a row stores none.)
  entry([](auto& e, auto&) { e.scope_uuid.value = V7(1, 6); }, CE::invalid_name, "an entry whose scope has no name");
  entry([](auto& e, auto& named) {
    e.name_vector_uuid.value = V7(1, 5);  // (Q261(b) = 1: the entry metadata carries no name_vector_uuid any more)
    named.entry.metadata.record.header.parent_uuid.value = V7(1, 5);
  }, CE::invalid_name, "an entry whose vector does not exist");
  {
    auto named = good;
    auto v = std::get<c::CatalogNameVector>(*named.vector.name);
    v.name_collision_policy_uuid.value = V7(1, 6);
    named.vector.name = c::CatalogNamePayload{v};
    InsertRefused(b, s, path, Request(n, named.EntryFirst()), CE::invalid_name, "a vector naming no collision policy");
  }
  // Relations.
  {
    auto named = good;
    named.vector.role = role;
    InsertRefused(b, s, path, Request(n, named.EntryFirst()), CE::invalid_role, "a name row outside the names relation");
    auto row = good.definition;
    row.role = 2;
    InsertRefused(b, s, path, Request(n, {row}), CE::invalid_role, "a policy row in the names relation");
    row = good.definition;
    row.role = 4;
    row.metadata.record.header.kind = c::CatalogRecordKind::audit_evidence;
    InsertRefused(b, s, path, Request(n, {row}), CE::invalid_role, "audit evidence outside role 6");
    row = good.definition;
    row.role = 4;
    row.metadata.record.header.kind = c::CatalogRecordKind::schema;
    InsertRefused(b, s, path, Request(n, {row}), CE::invalid_role, "a schema outside role 1");
  }
  // Name presence, payload and binding.
  {
    auto named = good;
    named.entry.name.reset();
    InsertRefused(b, s, path, Request(n, named.EntryFirst()), CE::invalid_insert, "a name row without its name");
    named = good;
    named.definition.name = good.entry.name;
    InsertRefused(b, s, path, Request(n, named.EntryFirst()), CE::invalid_insert, "a definition carrying a name");
    named = good;
    named.entry.metadata.record.payload = "x";
    InsertRefused(b, s, path, Request(n, named.EntryFirst()), CE::invalid_insert, "a name row with its own payload");
    named = good;
    auto v = std::get<c::CatalogNameVector>(*named.vector.name);
    v.object_uuid.value = V7(1, 7);
    named.vector.name = c::CatalogNamePayload{v};
    InsertRefused(b, s, path, Request(n, named.EntryFirst()), CE::invalid_insert, "a vector that disagrees with its metadata");
    named = good;
    auto e = std::get<c::CatalogNameEntry>(*named.entry.name);
    e.created_transaction_uuid.value = TxId(n + 1);
    named.entry.name = c::CatalogNamePayload{e};
    InsertRefused(b, s, path, Request(n, named.EntryFirst()), CE::invalid_insert, "an entry created by another transaction");
    auto row = good.definition;
    row.metadata.record.header.kind = c::CatalogRecordKind::database;
    row.role = 1;
    InsertRefused(b, s, path, Request(n, {row}), CE::invalid_insert, "a database record");
  }
  fs::remove(path);
}

// ---- One class in one scope under two collision policies ----------------------------------
// Startup refuses two entries of one class, scope and identifier profile
// under different collision policy bodies (conflicting_policy); the writer
// refuses invalid_name. A second descriptor and body, copies of the
// database's under new identities, are inserted by the transaction, which
// sees its own rows; its named object of the template's class and scope
// whose vector names the second descriptor is refused, and the same object
// under the database's policy is admitted.
void ConflictingPolicy(const Db& b, const NameTemplate& t, u16 role) {
  const auto path = b.Copy(b.bytes, "conflicting-policy.db");
  Session s(b, path);
  const u64 n = 2;
  Begin(s, n);
  const auto file = ReadAll(path);
  const auto ms = std::max(After(b, file, role), After(b, file, 5));
  std::optional<c::CatalogMetadataVersion> dm, bm;
  {
    RoleScope scope(b, 5);
    const auto rel = ReadRelation(b, file);
    for (const auto& l : rel.leaves)
      for (const auto& [version, m] : l.metadata)
        if (m.record.header.object_uuid.value == t.vector.name_collision_policy_uuid.value) dm = m;
    Check(dm.has_value(), "the database's collision policy descriptor");
    const auto descriptor = c::DecodeCatalogPolicyDescriptor(dm->record.payload);
    Check(descriptor.ok(), "the descriptor decodes");
    for (const auto& l : rel.leaves)
      for (const auto& [version, m] : l.metadata)
        if (m.record.header.object_uuid.value == descriptor.record->body_uuid) bm = m;
    Check(bm.has_value(), "the database's collision policy body");
  }
  const scratchbird::core::platform::TypedUuid tx{UuidKind::transaction, TxId(n)};
  auto body = *c::DecodeCatalogNamingCollisionPolicy(bm->record.payload).record;
  body.body_uuid = V7(ms, 0xf00001);
  body.generation = 1;
  for (std::size_t g = 0; g < body.group_count; ++g) {
    const auto fresh = V7(ms, 0xf10000 + static_cast<unsigned>(g));
    for (std::size_t k = 0; k < body.class_count; ++k)
      if (body.classes[k].group_uuid == body.groups[g].group_uuid) body.classes[k].group_uuid = fresh;
    body.groups[g].group_uuid = fresh;
  }
  body.origin_transaction_uuid = body.creating_transaction_uuid = tx;
  body.origin_local_transaction_id = body.creating_local_transaction_id = n;
  auto descriptor = *c::DecodeCatalogPolicyDescriptor(dm->record.payload).record;
  descriptor.policy_uuid = V7(ms, 0xf00002);
  descriptor.policy_version_uuid = V7(ms, 0xf00003);
  descriptor.body_uuid = body.body_uuid;
  descriptor.body_generation = 1;
  descriptor.generation = 1;
  descriptor.creating_transaction_number = n;
  descriptor.creating_transaction_uuid = descriptor.origin_transaction_uuid = tx;
  descriptor.origin_local_transaction_id = n;
  const auto row = [&](c::CatalogMetadataVersion m, const Uuid& object, unsigned k, std::vector<byte> payload) {
    m.record.header.object_uuid = {UuidKind::object, object};
    m.record.header.row_uuid = {UuidKind::row, V7(ms, 0xf20000 + k)};
    m.record.payload.assign(reinterpret_cast<const char*>(payload.data()), payload.size());
    m.definition_version = 1;
    m.creator_transaction_uuid = tx;
    m.creator_local_transaction_id = n;
    m.audit_uuid = EventRef(n);  // W3b-2b: the transaction's event
    /* SB_CATALOG_NO_NAME_REFERENCE (Q248 = 1; Q261(b) = 1, 2026-11-18): no default_name_uuid, no name_vector_uuid */
    db::CatalogInsertRow r;
    r.role = 5;
    r.row_uuid = m.record.header.row_uuid.value;
    r.version_uuid = VersionId(9000 + k);
    r.metadata = std::move(m);
    return r;
  };
  std::vector<byte> body_bytes(*c::CatalogNamingCollisionPolicyEncodedBytes(body));
  Check(c::EncodeCatalogNamingCollisionPolicyInto(body, body_bytes).ok(), "the second body encodes");
  std::vector<byte> descriptor_bytes(*c::CatalogPolicyDescriptorEncodedBytes(descriptor));
  Check(c::EncodeCatalogPolicyDescriptorInto(descriptor, descriptor_bytes).ok(), "the second descriptor encodes");
  const auto body_row = row(*bm, body.body_uuid, 1, body_bytes);
  const auto descriptor_row = row(*dm, descriptor.policy_uuid, 2, descriptor_bytes);
  Check(c::CatalogNamingCollisionPolicyMatchesMetadata(c::BorrowCatalogMetadataVersion(body_row.metadata)) &&
            c::CatalogPolicyDescriptorMatchesMetadata(c::BorrowCatalogMetadataVersion(descriptor_row.metadata)),
        "the second body and descriptor agree with their metadata");
  const auto policy = Request(n, {body_row, descriptor_row});
  // Where role 5 has no room left the policy takes a new page (it was skipped
  // here, which lost the case at 16 KiB once create packed role 5 tighter).
  ExpectInsertOrGrow(b, s, path, policy, "a second collision policy, inserted by the transaction", 3);
  const auto named = NamedAfter(b, ReadAll(path), t, role, ms + 1, 1, n, "w3b_other_policy");
  auto other = named;
  auto v = std::get<c::CatalogNameVector>(*other.vector.name);
  v.name_collision_policy_uuid = {UuidKind::object, descriptor.policy_uuid};
  other.vector.name = c::CatalogNamePayload{v};
  InsertRefused(b, s, path, Request(n, other.EntryFirst()), CE::invalid_name,
                "one class in one scope under a second collision policy");
  // The name rows grew with the language constants (SB_CATALOG_LANGUAGE_CONSTANTS):
  // where the names leaf has no room left, the same insert takes a new leaf.
  auto same = Request(n, named.Rows());
  if (InsertOracle(b, ReadAll(path), same)) {
    ExpectInsert(b, s, path, same, "the same object under the database's policy");
  } else {
    same.new_pages = PageIds(41);
    ExpectGrowingInsert(b, s.sink(), path, same, "the same object under the database's policy, on a new page");
  }
  std::cout << b.name << " conflicting policy page_size=" << b.size << " refused\n";
  fs::remove(path);
}

// ---- Name rows inside and below the names relation's keys ---------------------------------
void NameKeys(const Db& b, const NameTemplate& t, u16 role) {
  const auto path = b.Copy(b.bytes, "name-keys.db");
  RoleScope scope(b, 2);
  const auto file = ReadAll(path);
  const auto tree = ReadTree(b, file);
  const auto ms = After(b, file, role);
  u64 n = 2;
  bool between = false, below = false, below_full = false;
  // The vector and entry between two keys of a leaf with room for two cells.
  for (const auto i : tree.leaves) {
    const auto& leaf = tree.pages[i];
    if (between || FreeCells(b, file, leaf.number) < 2 || leaf.page.cells.size() < 3) continue;
    for (std::size_t k = 0; k + 1 < leaf.page.cells.size() && !between; ++k) {
      const auto first = Between(leaf.page.cells[k].key.row_uuid, leaf.page.cells[k + 1].key.row_uuid);
      if (!first) continue;
      const auto second = Between(*first, leaf.page.cells[k + 1].key.row_uuid);
      if (!second) continue;
      Session s(b, path);
      Begin(s, n);
      const auto named = NamedObject(b, ReadAll(path), t, role, V7(ms + 1, 0xe00001), *first, *second, 11, n,
                                     "w3b_between_keys");
      const auto request = Request(n, named.Rows());
      if (!InsertOracle(b, ReadAll(path), request)) {
        Rollback(*s.w, s.sink(), n++);
        continue;
      }
      ExpectInsert(b, s, path, request, "names between two keys");
      Commit(*s.w, s.sink(), n++);
      PeekSees(b, path, named.entry.row_uuid, named.entry.version_uuid, "names between two keys, committed");
      between = true;
    }
  }
  // Below the smallest key.
  {
    const auto now = ReadAll(path);
    const auto fresh = ReadTree(b, now);
    const auto& leftmost = fresh.pages[fresh.leaves.front()];
    const auto lowest = Ms(leftmost.page.cells.front().key.row_uuid);
    Session s(b, path);
    Begin(s, n);
    const auto named = NamedObject(b, now, t, role, V7(ms + 2, 0xe00002), V7(lowest - 1, 0xe00003),
                                   V7(lowest - 1, 0xe00004), 12, n, "w3b_below_keys");
    const auto request = Request(n, named.Rows());
    if (FreeCells(b, now, leftmost.number) < 2) {
      InsertRefused(b, s, path, request, CE::index_full, "names below the smallest key, its leaf full");
      below_full = true;
    } else if (InsertOracle(b, now, request)) {
      ExpectInsert(b, s, path, request, "names below the smallest key");
      Commit(*s.w, s.sink(), n);
      PeekSees(b, path, named.entry.row_uuid, named.entry.version_uuid, "names below the smallest key, committed");
      below = true;
    }
  }
  std::cout << b.name << " name keys page_size=" << b.size << " between=" << between << " below=" << below
            << " index_full_below=" << below_full << '\n';
  fs::remove(path);
}
}  // namespace

// step4: native_catalog_comment_insert_test includes this file for its
// databases, transactions and Verify (no expectation here changes).
#ifndef SB_CATALOG_NAME_INSERT_TEST_WITHOUT_MAIN
int main(int argc, char** argv) {
  unsigned profile = 0;
  try {
    if (argc == 3 && std::string(argv[1]) == "--profile") profile = static_cast<unsigned>(std::stoul(argv[2]));
    Check(profile < d::kCanonicalFilespacePageProfiles.size(), "a canonical page profile");
    const auto production = ProductionDb(profile);
    const auto& b = *production;
    const auto fresh = Verify(b, b.Copy(b.bytes, "fresh.db"));
    Check(fresh.full.ok(), "the production database passes full catalog verification");
    const auto t = Template(b, b.bytes);
    const auto places = Places(b, b.bytes);
    const auto role = DefinitionRole(places);
    Check(role.has_value(), "a relation with room for the definition");
    {
      // The names relation (role 2) against the startup complete-scan tier.
      RoleScope scope(b, 2);
      const auto rel = ReadRelation(b, b.bytes);
      std::size_t leaves = rel.leaves.size(), rows = 0;
      for (const auto& l : rel.leaves) rows += l.leaf.body.rows.size();
      std::cout << b.name << " names relation page_size=" << b.size << ": " << leaves << " base pages of "
                << db::NativeCatalogScanBasePages(b.size) << ", " << rows << " rows of " << db::kNativeCatalogScanRelationMaximumRows
                << " (startup complete-scan tier)\n";
    }
    std::cout << b.name << " names page_size=" << b.size << " definition role=" << *role
              << " template=" << t.entry.raw_name_text << '\n';
    const bool room = NamedStates(b, t, *role, fresh.names.definitions);
    NameCollisions(b, t, *role, room);
    NameRefusals(b, t, *role);
    TwoProfiles(b, t, *role);  // SB_WRITER_SCOPE_ONLY (owner 2026-12-18, Q3 = 1)
    ConflictingPolicy(b, t, *role);
    if (room) NameKeys(b, t, *role);
    if (room) NameSuccessors(b, t, *role, fresh.names.definitions);
    if (room) NameSuccessorOnNewLeaf(b, t, *role, fresh.names.definitions);  // step4
    if (room) NameCascade(b, t, *role, fresh.names.definitions);
    if (room) NameCascadePaths(b, t, *role, fresh.names.definitions);
    if (room) NameConflicts(b, t, *role, fresh.names.definitions);
    if (room) NameInsertCascade(b, t, *role, fresh.names.definitions);
    if (room) NameRowConflicts(b, t, *role, fresh.names.definitions);  // owner Q226
    if (room) NameDefaults(b, t, *role, fresh.names.definitions);      // owner Q227, Q235, Q228, Q247, Q249, Q250
    if (room) NameKeyPageCapacity(b, t, *role);                         // owner Q225
    if (room) AuditedChanges(b, t, *role, fresh.names.definitions);
    if (room) NameGrowth(b, t, *role, fresh.names.definitions);
    if (room) NameSplits(b, t, *role, fresh.names.definitions);
    // Long names past a root-branch split and a branch split below the root:
    // at 8 KiB only, on a database with room for them (2,048 pages); at the
    // larger sizes 600 long-named objects split no branch (measured).
    if (room && b.size == 8192) {
      const auto big = ProductionDb(profile, 2048);
      const auto big_fresh = Verify(*big, big->Copy(big->bytes, "fresh-big.db"));
      const auto big_role = DefinitionRole(Places(*big, big->bytes));
      Check(big_role.has_value(), "a relation with room for the definition, 2,048 pages");
      NameBranchSplits(*big, Template(*big, big->bytes), *big_role, big_fresh.names.definitions);
    }
    std::cout << "PASS native catalog name insert page_size=" << b.size << " checks=" << checks << '\n';
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "FAIL native catalog name insert profile=" << profile << ": " << e.what() << " checks=" << checks
              << '\n';
    return 1;
  }
}
#endif  // SB_CATALOG_NAME_INSERT_TEST_WITHOUT_MAIN
