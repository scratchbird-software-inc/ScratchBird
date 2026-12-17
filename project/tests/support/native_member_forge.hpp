// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_NATIVE_MEMBER_FORGE (filespace catalog P3, test support). Builds a MULTI-FILESPACE database from a production-created one, using ONLY
// production writers (nothing is patched by hand, no history is back-dated):
//   * the member file bytes: InitializeNativeFilespaceOnOpenDevice (the production page-zero / in-place allocation-map writer), on a new empty file;
//   * the catalog rows (the manifest, schema 65538 v2, and the locator row, subtype 63): WriteCatalogInsertVersions, inside a REAL transaction of the inventory
//     writer (Restart, Begin, the catalog.metadata_change event, Commit), so the rows become visible through MGA exactly as any committed row;
//   * the directory slot: UpdateNativeDirectorySlot through a FileDeviceCarefulWriteSink onto the kind-5 root.
// The forge exists because the engine has no ADD FILESPACE yet (P4): it is the TEST's stand-in, not a design. Members are stamped `initializing` (7) by the
// production initializer (that is what it writes); the slot and the catalog row carry the state under test. Per-spec switches build the faults.
#include "filespace_page_zero.hpp"
#include "native_catalog_visibility_lease_reader.hpp"
#include "native_fixed_root_memory_lease.hpp"
#include "native_catalog_version_writer.hpp"
#include "native_filespace_initialization.hpp"
#include "native_filespace_directory.hpp"
#include "transaction_inventory_writer.hpp"
#include "catalog_filespace_record_codec.hpp"
#include "catalog_filespace_locator_codec.hpp"
#include "catalog_filespace_constants.hpp"
#include "memory.hpp"
#include "memory_policy_config.hpp"
#include "uuid.hpp"
#include "catalog_change_event_fixture.hpp"
#include "native_offline_file_reader.hpp"
#include "native_growth_test_support.hpp"
#include "native_directory_proof_support.hpp"
#include "server/config.hpp"

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace scratchbird::tests::forge {
namespace p = scratchbird::core::platform;
namespace d = scratchbird::storage::disk;
namespace db = scratchbird::storage::database;
namespace pg = scratchbird::storage::page;
namespace cat = scratchbird::core::catalog;
namespace mem = scratchbird::core::memory;
namespace fs = std::filesystem;

inline p::Uuid NewId() {
  const auto id = scratchbird::core::uuid::IssueRuntimeIdentityV7();
  return id ? *id : p::Uuid{};
}

struct MemberSpec {
  std::string file_name = "member1.sbm";
  std::uint32_t page_size = 8192;
  std::uint64_t total_pages = 0;        // 0: MemberTotal(page_size) (OLD comment: SmallTotal; renamed 2026-12-15, same figures: a member has no resource pack)
  std::uint16_t role = 5;               // slot and manifest role
  std::uint16_t directory_state = 1;    // the slot's state; 0 = no slot is written
  std::uint16_t catalog_state = 1;      // the manifest's state; 0 = no manifest row is written
  bool create_file = true;              // false: the file is never created (missing member)
  bool write_locator = true;            // false: no locator row (the manifest still names the locator UUID)
  std::uint16_t locator_kind = 1;
  std::string locator_text;             // empty: file_name
  p::Uuid shadow_of;                    // nil
  bool shadow_of_root = false;          // the shadowed filespace is the root (role 2 shadows roles 1-4)
  bool garbage_file = false;            // not used by the forge; the proof writes the file itself
  // faults on the FILE (the slot and the rows stay as declared)
  std::optional<p::Uuid> file_database;     // the file's page zero names another database
  std::optional<p::Uuid> file_filespace;    // the file's page zero names another filespace UUID
  std::optional<std::uint32_t> file_page_size;  // the file is built at another size than the slot declares (the slot's profile stays)
  std::optional<std::uint64_t> truncate_to_pages;   // after the build the file is cut to this many of ITS pages
  std::uint64_t slot_floor_pages = 0;   // 0: the declared total pages; else the slot's floor (to build "below floor")
  // out
  p::Uuid filespace, locator, request, page_zero;
  std::uint64_t built_total_pages = 0;
};
struct ForgeOutcome {
  bool ok = false;
  std::string error;
};

struct BoundMemory {
  mem::MemoryManager manager;
  mem::HierarchicalMemoryBudgetLedger ledger{3, 5};
  db::NativeStorageMemoryBinding binding;
  db::NativeStorageMemory memory;
  bool ok = true;
  static auto Policy(std::uint64_t bytes) {
    auto policy = mem::DefaultLocalEngineMemoryPolicy();
    policy.hard_limit_bytes = policy.per_context_limit_bytes = 4 * bytes;
    policy.soft_limit_bytes = 0;
    return policy;
  }
  BoundMemory(const p::Uuid& database, std::uint64_t bytes) : manager(Policy(bytes)), binding{database, NewId(), NewId(), NewId()} {
    mem::ReservationBackedMemoryResourceRequest r;
    r.memory_manager = &manager;
    r.reservation_ledger = &ledger;
    r.consumer_kind = mem::ReservationBackedMemoryConsumerKind::background_maintenance;
    r.category = mem::MemoryCategory::page_buffer;
    r.requested_bytes = bytes;
    r.memory_class = "page_buffer";
    r.route_label = "member forge read";
    r.purpose = "the forge's own offline read";
    r.binary_operation_uuid = binding.operation_uuid.bytes;
    r.binary_ownership[mem::MemoryBinaryScopeKind::database] = binding.database_uuid.bytes;
    r.binary_ownership[mem::MemoryBinaryScopeKind::owner] = binding.owner_uuid.bytes;
    r.binary_ownership[mem::MemoryBinaryScopeKind::context] = binding.context_uuid.bytes;
    r.scope_chain = {{mem::HierarchicalMemoryScopeKind::process, {}, NewId().bytes},
                     {mem::HierarchicalMemoryScopeKind::database, {}, binding.database_uuid.bytes}};
    r.provenance.source = mem::HierarchicalMemoryBudgetProvenanceSource::server_runtime_api;
    r.provenance.source_label = "member forge";
    for (const auto& scope : r.scope_chain) {
      mem::HierarchicalMemoryBudget b;
      b.scope = scope;
      b.hard_limit_bytes = bytes;
      b.provenance = r.provenance;
      if (!ledger.SetBudget(b).ok()) ok = false;
    }
    auto grant = mem::AcquireReservationBackedMemoryResource(r);
    if (!grant.ok()) { ok = false; return; }
    auto adopted = db::AdoptNativeStorageMemory(binding, grant.resource);
    if (!adopted.ok()) { ok = false; return; }
    memory = std::move(adopted.memory);
  }
};

// The primary's manifest row, as the production visibility reader reads it (the template every member row is copied from).
struct Template {
  bool ok = false;
  p::Uuid database, filespace;
  std::uint32_t page_size = 0;
  d::FilespacePageZero zero;
  cat::CatalogMetadataVersion manifest;   // the primary's manifest row (kind filespace, subtype 12)
  // The primary's name vector and its entry (a definition without a name is refused by the open's name verification, so every forged manifest is named).
  cat::CatalogMetadataVersion vector_meta, entry_meta;
  cat::CatalogNameVector vector;
  cat::CatalogNameEntry entry;
  bool has_names = false;
};
inline Template ReadTemplate(const fs::path& path) {
  Template out;
  d::FileDevice device;
  if (!device.Open(path.string(), d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok()) return out;
  const auto zero = d::ReadFilespacePageZeroFromOpenDevice(device);
  if (!zero.ok()) return out;
  out.zero = *zero.record;
  out.page_size = zero.record->bootstrap.page_size_bytes;
  out.database = zero.record->bootstrap.database_uuid;
  out.filespace = zero.record->bootstrap.filespace_uuid;
  const auto profile = zero.record->bootstrap.page_size_profile_uuid;
  const auto budget = db::NativeHostedSourceBackingBytes(out.page_size);
  const db::NativeCatalogRelationMemoryLimits limits{profile, 1, db::NativeCatalogScanBasePages(out.page_size), db::kNativeCatalogScanRelationMaximumRows,
      db::kNativeCatalogScanRelationMaximumRows, db::NativeCatalogScanNavigationLimits(out.page_size),
      db::NativeNameTreeNavigationLimits(out.page_size, db::kNativeCatalogScanRelationMaximumRows)};
  BoundMemory workspace_memory(out.database, db::NativeCatalogVisibilityWorkspaceBytes(limits)), source_memory(out.database, 32ull * 1024 * 1024);
  if (!workspace_memory.ok || !source_memory.ok) return out;
  auto prepared = db::PrepareNativeCatalogVisibilityRead(limits, workspace_memory.memory, workspace_memory.binding);
  if (!prepared.ok()) return out;
  const std::array<d::NativeFilespaceDevice, 1> devices{{{out.filespace, profile, &device}}};
  auto source = db::AcquireNativeFixedRootMemoryLease(out.database, devices, out.filespace, {budget, 32ull * 1024 * 1024}, source_memory.memory,
                                                      source_memory.binding);
  if (!source.ok()) return out;
  const auto rows = db::NativeCatalogVisibilityLeaseReader::ReadCommittedSelected(*source.lease, 2, 1, budget, prepared.workspace);
  if (!rows.ok()) return out;
  for (const auto& row : rows.rows) {
    if (row.metadata.record.header.deleted || row.metadata.record.header.kind != cat::CatalogRecordKind::filespace ||
        row.metadata.object_subtype != cat::CatalogObjectSubtype::filespace)
      continue;
    out.manifest = cat::MaterializeCatalogMetadataVersion(row.metadata);
    out.ok = true;
  }
  if (out.ok) {
    const auto names = db::NativeCatalogVisibilityLeaseReader::ReadCommittedSelected(*source.lease, 2, 2, budget, prepared.workspace);
    if (!names.ok()) { out.ok = false; return out; }
    bool have_vector = false, have_entry = false;
    for (const auto& row : names.rows) {
      if (!row.name_payload || row.metadata.record.header.deleted || row.provisional) continue;
      if (const auto* v = std::get_if<cat::CatalogNameVectorView>(&*row.name_payload)) {
        if (v->object_uuid.value == out.manifest.record.header.object_uuid.value && !have_vector) {
          out.vector = cat::MaterializeCatalogNameVector(*v);
          out.vector_meta = cat::MaterializeCatalogMetadataVersion(row.metadata);
          have_vector = true;
        }
      } else if (const auto* e = std::get_if<cat::CatalogNameEntryView>(&*row.name_payload)) {
        if (e->object_uuid.value == out.manifest.record.header.object_uuid.value && !have_entry) {
          out.entry = cat::MaterializeCatalogNameEntry(*e);
          out.entry_meta = cat::MaterializeCatalogMetadataVersion(row.metadata);
          have_entry = true;
        }
      }
    }
    out.has_names = have_vector && have_entry;
  }
  source.lease.Reset();
  (void)device.Close();
  return out;
}

// Builds the member FILE with the production initializer; returns the receipt's page-zero UUID.
inline bool BuildMemberFile(const fs::path& path, const p::Uuid& database, const d::FilespaceBootstrap& root_bootstrap, MemberSpec& spec, std::string& error) {
  const auto page_size = spec.file_page_size.value_or(spec.page_size);
  const auto* profile = d::FindCanonicalFilespacePageProfileForSize(page_size);
  if (!profile) { error = "unknown member page size"; return false; }
  d::FileDevice device;
  const auto opened = device.Open(path.string(), d::FileOpenMode::create_new, d::DatabaseFileOwnership::native_data_file);
  if (!opened.ok()) { error = "member file create: " + opened.diagnostic.diagnostic_code; return false; }
  db::NativeFilespaceInitializationRequest request;
  request.bootstrap = root_bootstrap;
  request.bootstrap.database_uuid = spec.file_database.value_or(database);
  request.bootstrap.filespace_uuid = spec.file_filespace.value_or(spec.filespace);
  request.bootstrap.page_size_profile_uuid = profile->uuid;
  request.bootstrap.page_size_bytes = page_size;
  request.bootstrap.filespace_role = spec.role;
  request.bootstrap.lifecycle_state = 7;  // what the production initializer requires and writes (the slot carries the state under test)
  request.operation_uuid = NewId();
  request.writer_uuid = NewId();
  request.policy_snapshot_uuid = NewId();
  request.creator.transaction_uuid = {p::UuidKind::transaction, NewId()};
  request.creator.local_id = scratchbird::transaction::mga::MakeLocalTransactionId(2);
  request.creator.scope = scratchbird::transaction::mga::TransactionScope::local_node;
  request.creation_utc_millis = 1789357072000ULL;
  request.total_pages = spec.built_total_pages;
  scratchbird::core::uuid::StandaloneUuidV7Issuer issuer({request.bootstrap.database_uuid, request.policy_snapshot_uuid}, scratchbird::core::uuid::kStandardLocalClockUuidV7Policy);
  const std::uint64_t image_bytes = std::max<std::uint64_t>(16ull * 1024 * 1024, 8ull * spec.built_total_pages * page_size);
  const auto created = db::InitializeNativeFilespaceOnOpenDevice(device, request, image_bytes, issuer);
  if (!created.ok()) { error = "InitializeNativeFilespaceOnOpenDevice refused (error " + std::to_string(static_cast<int>(created.error)) + ")"; (void)device.Close(); return false; }
  spec.page_zero = created.receipt->page_zero_uuid;
  if (spec.truncate_to_pages) {
    // The production device has no shrink here; the proof cuts the closed file with the OS (a fault, built on purpose).
    (void)device.Close();
    std::error_code ec;
    fs::resize_file(path, *spec.truncate_to_pages * static_cast<std::uint64_t>(page_size), ec);
    if (ec) { error = "resize_file: " + ec.message(); return false; }
    return true;
  }
  return device.Close().ok();
}

struct Writing {
  d::FileDevice device;
  std::optional<d::FileDeviceCarefulWriteSink> sink;
  std::unique_ptr<scratchbird::core::uuid::StandaloneUuidV7Issuer> issuer;
  std::optional<pg::TransactionInventoryWriter> writer;
  db::CatalogVersionWriterBinding binding;
  pg::TransactionHeaderRecord header;
  std::uint64_t order = 0;
  p::Uuid event;
};

// Forges `specs` into the closed production-created root at `root_path`: files first, then ONE committed transaction with the rows, then the slots.
inline ForgeOutcome ForgeMembers(const fs::path& root_path, std::vector<MemberSpec>& specs) {
  ForgeOutcome out;
  const auto fail = [&](std::string why) { out.error = std::move(why); return out; };
  const auto tpl = ReadTemplate(root_path);
  if (!tpl.ok) return fail("the primary's manifest row could not be read");
  const auto zero = tpl.zero;
  const auto directory_root = scratchbird::tests::directory::DirectoryRoot(zero);
  if (!directory_root) return fail("no kind-5 root");
  const std::uint32_t root_size = zero.bootstrap.page_size_bytes;
  // 1. identities and files
  std::uint32_t index = 0;
  for (auto& spec : specs) {
    ++index;
    spec.filespace = NewId();
    spec.locator = NewId();
    spec.request = NewId();
    if (spec.shadow_of_root) spec.shadow_of = tpl.filespace;
    spec.built_total_pages = spec.total_pages ? spec.total_pages : scratchbird::tests::growth::MemberTotal(spec.file_page_size.value_or(spec.page_size));
    if (spec.create_file) {
      std::string error;
      if (!BuildMemberFile(root_path.parent_path() / spec.file_name, tpl.database, zero.bootstrap, spec, error)) return fail(spec.file_name + ": " + error);
    }
  }
  // 2. one committed transaction with the rows
  bool any_rows = false;
  for (const auto& spec : specs) any_rows = any_rows || spec.catalog_state != 0;
  if (any_rows) {
    Writing w;
    std::optional<d::FilespaceRootReference> catalog_root, state_root, allocation_root, configuration_root, security_root;
    for (const auto& root : zero.roots) {
      if (root.kind == 2) catalog_root = root;
      if (root.kind == 4) state_root = root;
      if (root.kind == 3) allocation_root = root;
      if (root.kind == 6) configuration_root = root;
      if (root.kind == 7) security_root = root;
    }
    if (!catalog_root || !state_root || !allocation_root || !configuration_root || !security_root) return fail("page zero names no root set");
    if (!w.device.Open(root_path.string(), d::FileOpenMode::open_existing, d::DatabaseFileOwnership::native_data_file).ok()) return fail("open the root for writing");
    w.issuer = std::make_unique<scratchbird::core::uuid::StandaloneUuidV7Issuer>(
        scratchbird::core::uuid::StandaloneUuidV7Binding{tpl.database, NewId()}, scratchbird::core::uuid::kStandardLocalClockUuidV7Policy);
    pg::TransactionWriterBinding tb;
    tb.database_uuid = tpl.database;
    tb.state_root = *state_root;
    tb.allocation_root = *allocation_root;
    tb.issuer = w.issuer.get();
    w.sink.emplace(w.device);
    w.writer.emplace(tb);
    if (!w.writer->Adopt(*w.sink).ok()) return fail("the transaction writer does not restart the file");
    w.header.transaction_uuid = NewId();
    w.header.policy_snapshot_uuid = scratchbird::tests::offline::GenesisPolicySnapshotOf(root_path, root_size);
    const auto begun = w.writer->Begin(*w.sink, w.header);
    if (!begun.ok() || !begun.transaction_order) return fail("BEGIN of the forging transaction");
    w.order = *begun.transaction_order;
    w.binding.database_uuid = tpl.database;
    w.binding.catalog_root = *catalog_root;
    w.binding.state_root = *state_root;
    w.binding.configuration_root = *configuration_root;
    w.binding.security_root = *security_root;
    w.binding.allocation_root = *allocation_root;
    w.event = NewId();
    const auto now_us = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    const auto event = scratchbird::tests::catalog_change_event::WriteEvent(*w.sink, w.binding, w.order, w.header.transaction_uuid, w.event, NewId(), NewId(), NewId(), now_us);
    if (!event.ok()) return fail("the catalog.metadata_change event of the forging transaction");
    const auto decoded = cat::DecodeCatalogFilespaceRecord(tpl.manifest.record.payload);
    if (!decoded.ok()) return fail("the primary's manifest payload does not decode");
    db::CatalogInsertRequest request;
    request.transaction_order = w.order;
    request.transaction_uuid = w.header.transaction_uuid;
    index = 0;
    for (auto& spec : specs) {
      ++index;
      if (spec.catalog_state == 0) continue;
      const auto* profile = d::FindCanonicalFilespacePageProfileForSize(spec.page_size);
      auto manifest = *decoded.record;
      manifest.filespace_uuid = {p::UuidKind::filespace, spec.filespace};
      manifest.filespace_role = spec.role;
      manifest.first_filespace = manifest.startup_authority = manifest.catalog_persistence_owner = manifest.filespace_manifest_owner = manifest.recovery_evidence_owner = false;
      manifest.state = spec.catalog_state;
      manifest.physical_filespace_id = index;
      manifest.page_size_profile_uuid = profile->uuid;
      manifest.locator_uuid = spec.locator;
      manifest.shadow_of_uuid = spec.shadow_of;
      manifest.creation_request_uuid = spec.request;
      manifest.registered_txn = manifest.last_lifecycle_transaction = manifest.creator_transaction_number = w.order;
      const auto payload = cat::EncodeCatalogFilespaceRecord(manifest);
      if (!payload.ok()) return fail("the member manifest does not encode");
      const auto stamp = [&](cat::CatalogMetadataVersion& m, const p::TypedUuid& object) {
        m.record.header.object_uuid = object;
        m.record.header.row_uuid = {p::UuidKind::row, NewId()};
        m.record.header.deleted = false;
        m.creator_transaction_uuid = {p::UuidKind::transaction, w.header.transaction_uuid};
        m.creator_local_transaction_id = w.order;
        m.definition_version = 1;
        m.audit_uuid = {p::UuidKind::object, w.event};
      };
      db::CatalogInsertRow row;
      row.role = 1;
      row.metadata = tpl.manifest;
      stamp(row.metadata, {p::UuidKind::object, NewId()});
      row.metadata.record.payload.assign(reinterpret_cast<const char*>(payload.bytes.data()), payload.bytes.size());
      row.row_uuid = row.metadata.record.header.row_uuid.value;
      row.version_uuid = NewId();
      const auto manifest_object = row.metadata.record.header.object_uuid;
      request.rows.push_back(std::move(row));
      if (tpl.has_names) {
        const p::TypedUuid vector_id{p::UuidKind::object, NewId()}, entry_id{p::UuidKind::object, NewId()};
        db::CatalogInsertRow vrow;
        vrow.role = 2;
        vrow.metadata = tpl.vector_meta;
        stamp(vrow.metadata, vector_id);
        vrow.metadata.record.header.parent_uuid = manifest_object;
        vrow.metadata.record.payload.clear();
        auto vector = tpl.vector;
        vector.name_vector_uuid = vector_id;
        vector.object_uuid = manifest_object;
        vector.catalog_generation_id = vrow.metadata.catalog_generation;
        vrow.name = cat::CatalogNamePayload{vector};
        vrow.row_uuid = vrow.metadata.record.header.row_uuid.value;
        vrow.version_uuid = NewId();
        request.rows.push_back(std::move(vrow));
        db::CatalogInsertRow erow;
        erow.role = 2;
        erow.metadata = tpl.entry_meta;
        stamp(erow.metadata, entry_id);
        erow.metadata.record.header.parent_uuid = vector_id;
        erow.metadata.record.payload.clear();
        auto entry = tpl.entry;
        entry.name_entry_uuid = entry_id;
        entry.name_vector_uuid = vector_id;
        entry.object_uuid = manifest_object;
        entry.raw_name_text = "forged_member_" + std::to_string(index) + "_" + std::to_string(static_cast<unsigned>(spec.filespace.bytes[15]));
        entry.default_for_object = true;
        entry.default_for_language = true;
        entry.created_transaction_uuid = {p::UuidKind::transaction, w.header.transaction_uuid};
        entry.catalog_generation_id = erow.metadata.catalog_generation;
        erow.name = cat::CatalogNamePayload{entry};
        erow.row_uuid = erow.metadata.record.header.row_uuid.value;
        erow.version_uuid = NewId();
        request.rows.push_back(std::move(erow));
      }
      if (spec.write_locator) {
        cat::CatalogFilespaceLocator locator;
        locator.locator_uuid = spec.locator;
        locator.filespace_uuid = spec.filespace;
        locator.locator_kind = spec.locator_kind;
        const std::string text = spec.locator_text.empty() ? spec.file_name : spec.locator_text;
        locator.locator_bytes.assign(reinterpret_cast<const p::byte*>(text.data()), reinterpret_cast<const p::byte*>(text.data()) + text.size());
        locator.locator_generation = 1;
        locator.creator_transaction_number = w.order;
        const auto lp = cat::EncodeCatalogFilespaceLocator(locator);
        if (!lp.ok()) return fail("the locator row does not encode");
        db::CatalogInsertRow lrow;
        lrow.role = 1;
        lrow.metadata = tpl.manifest;
        stamp(lrow.metadata, {p::UuidKind::object, spec.locator});
        lrow.metadata.object_subtype = cat::CatalogObjectSubtype::filespace_locator;
        lrow.metadata.record.payload.assign(reinterpret_cast<const char*>(lp.bytes.data()), lp.bytes.size());
        lrow.row_uuid = lrow.metadata.record.header.row_uuid.value;
        lrow.version_uuid = NewId();
        request.rows.push_back(std::move(lrow));
      }
    }
    for (int i = 0; i < 8; ++i) request.new_pages.push_back({NewId(), NewId()});
    const auto written = db::WriteCatalogInsertVersions(*w.sink, w.binding, request);
    if (!written.ok()) return fail(std::string("the catalog rows were refused: ") + db::CatalogVersionWriteErrorName(written.error));
    const auto done_ns = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    if (!w.writer->Commit(*w.sink, w.order, done_ns).ok() || w.writer->failed()) return fail("COMMIT of the forging transaction");
    w.sink.reset();
    w.writer.reset();
    (void)w.device.Close();
  }
  // 3. the slots
  bool any_slot = false;
  for (const auto& spec : specs) any_slot = any_slot || spec.directory_state != 0;
  if (any_slot) {
    d::FileDevice device;
    if (!device.Open(root_path.string(), d::FileOpenMode::open_existing, d::DatabaseFileOwnership::native_data_file).ok()) return fail("open the root for the slots");
    d::FileDeviceCarefulWriteSink sink(device);
    const std::uint64_t page_offset = directory_root->page_number * static_cast<std::uint64_t>(root_size);
    std::uint32_t slot = 1;
    index = 0;
    for (auto& spec : specs) {
      ++index;
      if (spec.directory_state == 0) continue;
      const auto* profile = d::FindCanonicalFilespacePageProfileForSize(spec.page_size);
      pg::NativeFilespaceDirectoryRecord record;
      record.bootstrap = zero.bootstrap;
      record.bootstrap.filespace_uuid = spec.filespace;
      record.bootstrap.page_size_profile_uuid = profile->uuid;
      record.bootstrap.page_size_bytes = spec.page_size;
      record.bootstrap.filespace_role = spec.role;
      record.bootstrap.lifecycle_state = spec.directory_state;
      record.locator_uuid = spec.locator;
      record.page_zero_uuid = spec.page_zero.is_nil() ? NewId() : spec.page_zero;
      record.page_zero_generation = 1;
      record.root_set_generation = 1;
      record.total_pages = spec.slot_floor_pages ? spec.slot_floor_pages : spec.built_total_pages;
      record.creation_request_uuid = spec.request;
      record.shadow_of_uuid = spec.shadow_of;
      record.physical_filespace_id = index;
      record.state_generation = 1;
      const auto written = pg::UpdateNativeDirectorySlot(sink, page_offset, root_size, slot++, &record, tpl.database);
      if (!written.ok()) return fail("the directory slot write was refused");
    }
    (void)device.Close();
  }
  out.ok = true;
  return out;
}
}  // namespace scratchbird::tests::forge
