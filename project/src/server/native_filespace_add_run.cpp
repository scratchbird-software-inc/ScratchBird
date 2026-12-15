// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
// SEARCH_KEY: SB_FILESPACE_ADD_RUN. See the header.
#include "native_filespace_add_run.hpp"

#include "careful_write.hpp"
#include "catalog_filespace_locator_codec.hpp"
#include "catalog_filespace_record_codec.hpp"
#include "core/catalog/catalog_isolation_profile.hpp"
#include "disk_device.hpp"
#include "filespace_bootstrap.hpp"
#include "filespace_page_zero.hpp"
#include "native_filespace_initialization.hpp"
#include "native_locator_resolver.hpp"
#include "node_uuid_issuer.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <sys/stat.h>
#include <unistd.h>

namespace scratchbird::server {
#if defined(SB_FILESPACE_ADD_TEST_SEAMS)
namespace {
std::function<void(FilespaceAddPhase, const core::platform::Uuid&, std::uint64_t, const core::platform::Uuid&)> g_phase_hook;
}
void SetFilespaceAddPhaseHookForTest(
    std::function<void(FilespaceAddPhase, const core::platform::Uuid&, std::uint64_t, const core::platform::Uuid&)> hook) {
  g_phase_hook = std::move(hook);
}
#define SB_ADD_PHASE(p) \
  do { if (g_phase_hook) g_phase_hook(p, session.session, session.order, session.txn); } while (0)
#else
#define SB_ADD_PHASE(p) do {} while (0)
#endif
namespace {
namespace db = storage::database;
namespace dk = storage::disk;
namespace pg = storage::page;
namespace cat = core::catalog;
using Uuid = core::platform::Uuid;
using C = db::FilespaceAddCode;
using Cause = db::FilespaceAddCause;

std::uint64_t NowNs() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

struct Session {
  bool ok = false;
  NativeLoopTransactionError error = NativeLoopTransactionError::none;  // NEW (SU-1): why the open was refused
  Uuid session, attachment, txn;
  std::uint64_t order = 0;
};
Session OpenSession(NativeDatabaseLoop& loop, const NativeLoopGrowthKit& kit, const Uuid& principal) {
  Session out;
  const auto id = [] { const auto v = core::uuid::IssueRuntimeIdentityV7(); return v ? *v : Uuid{}; };
  NativeLoopSessionOpenRequest request;
  request.connection_uuid = id();
  request.session_uuid = id();
  request.attachment_uuid = id();
  if (request.connection_uuid.is_nil() || request.session_uuid.is_nil() || request.attachment_uuid.is_nil()) return out;
  const auto now = NowNs();
  request.connection.opened_at_utc_ns = now;
  request.connection.transport = pg::LedgerTransport::in_process;  // a thread of this process
  request.connection.peer_address_type = pg::LedgerPeerAddressType::none;
  request.session.principal_uuid = principal;
  request.session.policy_snapshot_uuid = kit.policy_snapshot_uuid;
  request.session.settings.isolation_profile = static_cast<std::uint8_t>(cat::IsolationProfileKind::snapshot_stable);
  request.session.settings.read_only = false;
  request.session.opened_at_utc_ns = now;
  out.session = request.session_uuid;
  out.attachment = request.attachment_uuid;
  const auto opened = loop.SubmitOpenSession(std::move(request)).get();
  out.error = opened.error;
  if (!opened.ok()) return out;
  out.order = opened.begun_order;
  out.txn = opened.begun_uuid;
  out.ok = true;
  return out;
}

bool SameLocator(const NativeDatabaseLoop::FilespaceCatalogView::Locator& l, const db::FilespaceAddRequest& r) {
  return l.kind == r.locator_kind && l.bytes == r.locator_bytes;
}

}  // namespace

db::FilespaceAddResult RunFilespaceAdd(const FilespaceAddRunInputs& in) noexcept {
  db::FilespaceAddResult out;
  out.request_uuid = in.request.request_uuid;
  out.page_size_profile_uuid = in.request.page_size_profile_uuid;
  try {
    if (!in.loop || !in.kit) { out.code = C::database_unavailable; return out; }
    auto& loop = *in.loop;
    const auto& kit = *in.kit;
    const auto& r = in.request;
    // shape (no I/O)
    if (const auto shape = db::CheckFilespaceAddRequestShape(r, kit.database_uuid); shape != C::none) { out.code = shape; return out; }
    // authorization (P4a): the caller must be an agent principal of this database whose projected rights hold FILESPACE_LIFECYCLE_CONTROL. A USER principal
    // (with one role) needs the user + role projection, which is not built: PERMISSION_DENIED detail 1 (RED-by-design). detail 2: a principal lacking the right.
    {
      const NativeAgentPrincipalFact* found = nullptr;
      for (const auto* f : {&kit.agents.l5, &kit.agents.fcma, &kit.agents.pama, &kit.agents.growth_worker})
        if (!f->principal_uuid.is_nil() && f->principal_uuid == in.authorization.principal_uuid) found = f;
      if (!found) { out.code = C::permission_denied; out.detail = 1; return out; }
      if (!found->right_lifecycle_control) { out.code = C::permission_denied; out.detail = 2; return out; }
    }
    // the worker itself must be provisioned (its own principal) with the rights its work needs
    if (in.actor.principal_uuid.is_nil()) { out.code = C::permission_denied; out.detail = 3; return out; }
    if (!in.actor.right_lifecycle_control || !in.actor.right_evidence_append) { out.code = C::permission_denied; out.detail = 4; return out; }
    if (in.cancel && in.cancel->load()) { out.code = C::cancelled; return out; }

    // S2 admission against COMMITTED state (no effect yet)
    const auto view = loop.ReadFilespaceCatalog();
    if (!view.ok() || !view.has_template || !view.has_names) { out.code = C::database_unavailable; out.detail = static_cast<std::uint16_t>(view.error); return out; }
    for (const auto& m : view.members)
      if (!m.request_uuid.is_nil() && m.request_uuid == r.request_uuid) {
        // replay (keyed on the committed manifest's creation_request_uuid: no separate request row exists)
        bool same = m.role == r.role && m.profile_uuid == r.page_size_profile_uuid;
        bool locator_same = false;
        for (const auto& l : view.locators)
          if (l.locator_uuid == m.locator_uuid) locator_same = SameLocator(l, r);
        if (!same || !locator_same) { out.code = C::request_retry_conflict; return out; }
        out.code = C::add_completed;
        out.replayed = true;
        out.filespace_uuid = m.filespace_uuid;
        out.state = m.state;
        // OLD (P4a): admission = at_next_open. NEW (P4b, owner Q4 = 1): what this process's serving cohort says (memory only), no retry of the admission.
        out.admission = loop.IsFilespaceSupplied(m.filespace_uuid) ? db::FilespaceAdmission::live : db::FilespaceAdmission::deferred_not_supplied_at_replay;
        return out;
      }
    const auto* profile = dk::FindCanonicalFilespacePageProfile(r.page_size_profile_uuid);
    if (!profile) { out.code = C::page_profile_unsupported; return out; }
    const std::uint32_t page_size = profile->page_size_bytes;
    const std::uint64_t total = r.initial_pages ? r.initial_pages : (r.initial_bytes + page_size - 1) / page_size;
    if (total < 4 || total > (std::uint64_t{1} << 40) / page_size) { out.code = C::initial_size_invalid; return out; }
    // locator policy (default data policy: kind 1 only, inside the root file's directory). P4a builds ONE path component (a file directly in the root's
    // directory); a separator in the bytes is LOCATOR_POLICY_REFUSED detail 1 (subdirectories: not built). Kinds 2/3 need the sysarch right (P7): detail 2.
    if (r.locator_kind != 1) { out.code = C::locator_policy_refused; out.detail = 2; return out; }
    for (auto b : r.locator_bytes)
      if (b == 0 || b == '/') { out.code = C::locator_policy_refused; out.detail = 1; return out; }
    {
      const std::string name(r.locator_bytes.begin(), r.locator_bytes.end());
      if (name == "." || name == "..") { out.code = C::locator_policy_refused; out.detail = 3; return out; }
    }
    for (const auto& l : view.locators)
      if (SameLocator(l, r)) { out.code = C::locator_in_use; out.cause = Cause::locator_bound; return out; }
    for (const auto& n : r.names)
      for (const auto& existing : view.filespace_names)
        if (existing.language_uuid == n.language_uuid && existing.name == n.name) { out.code = C::name_conflict; return out; }
    if (!view.has_free_slot) { out.code = C::directory_full; return out; }
    const std::filesystem::path root(in.database_path);
    const std::filesystem::path member_path = root.parent_path() / std::string(r.locator_bytes.begin(), r.locator_bytes.end());
    {
      struct stat st {};
      if (::lstat(member_path.c_str(), &st) == 0) {
        // something exists at the locator: never touched in P4a (reuse of an empty / provably-own orphan file is not built)
        out.code = C::locator_in_use;
        out.cause = S_ISREG(st.st_mode) ? Cause::locator_foreign_file : Cause::locator_unproven_file;
        return out;
      }
      if (errno != ENOENT) { out.code = C::locator_unresolvable; out.os_error = errno; return out; }
    }

    // S1: the worker's session and its ONE snapshot transaction T
    const Session session = OpenSession(loop, kit, in.actor.principal_uuid);
    // NEW (SU-1, SB_NATIVE_WRITE_GATE): detail 11 = the write gate is closed (the worker's session was refused DATABASE.WRITE_GATE_CLOSED);
    // 10 stays every other session-open refusal.
    if (!session.ok) {
      out.code = C::database_unavailable;
      out.detail = session.error == NativeLoopTransactionError::write_gate_closed ? 11 : 10;
      return out;
    }
    out.transaction_uuid = session.txn;
    SB_ADD_PHASE(FilespaceAddPhase::transaction_begun);
    const auto end_session = [&] {
      NativeLoopSessionEndRequest end;
      end.session_uuid = session.session;
      end.reason = pg::LedgerEndReason::closed_by_server;
      (void)loop.SubmitEndSession(end).get();  // rolls back whatever is still open
    };

    // S3 identities
    core::uuid::StandaloneUuidV7Issuer issuer({kit.database_uuid, kit.policy_snapshot_uuid}, core::uuid::kStandardLocalClockUuidV7Policy);
    const auto issue = [&]() -> Uuid {
      const auto v = issuer.Issue(core::platform::UuidKind::object);
      return v.ok() ? v.value->value : Uuid{};
    };
    const Uuid filespace = issue(), locator = issue();
    if (filespace.is_nil() || locator.is_nil()) { end_session(); out.code = C::database_unavailable; out.detail = 11; return out; }
    out.filespace_uuid = filespace;

    // the root's bootstrap (page zero), read through a read-only served duplicate
    dk::FilespaceBootstrap root_bootstrap;
    {
      dk::FileDevice reader;
      if (!reader.OpenServed(kit.lease, in.database_path, dk::FileOpenMode::open_existing_read_only).ok()) {
        end_session(); out.code = C::database_unavailable; out.detail = 12; return out;
      }
      const auto zero = dk::ReadFilespacePageZeroFromOpenDevice(reader);
      (void)reader.Close();
      if (!zero.ok()) { end_session(); out.code = C::database_unavailable; out.detail = 13; return out; }
      root_bootstrap = zero.record->bootstrap;
    }

    // S4 the member file: O_EXCL + native ownership, native reservation, the production initializer (identity stamp first, page zero last), sync + readback
    bool created = false;
    const auto unlink_own = [&] {
      if (created) { std::error_code ec; std::filesystem::remove(member_path, ec); created = false; }
    };
    const auto fail_physical = [&](C code, std::uint16_t detail, std::int32_t os) {
      unlink_own();
      end_session();
      out.code = code;
      out.detail = detail;
      out.os_error = os;
      return out;
    };
    std::uint64_t page_zero_total = 0;
    Uuid page_zero_uuid;
    {
      dk::FileDevice device;
      const auto opened = device.Open(member_path.string(), dk::FileOpenMode::create_new, dk::DatabaseFileOwnership::native_data_file);
      if (!opened.ok()) return fail_physical(C::create_file_failed, 0, errno);
      created = true;
      const std::uint64_t bytes = total * page_size;
      const auto reserved = dk::ExtendFileDeviceTo(device, bytes, dk::CarefulExtendReservation::require_native);
      if (!reserved.ok()) { (void)device.Close(); return fail_physical(C::reservation_failed, static_cast<std::uint16_t>(reserved.error), 0); }
      db::NativeFilespaceInitializationRequest init;
      init.bootstrap = root_bootstrap;
      init.bootstrap.filespace_uuid = filespace;
      init.bootstrap.page_size_profile_uuid = profile->uuid;
      init.bootstrap.page_size_bytes = page_size;
      init.bootstrap.filespace_role = r.role;
      init.bootstrap.lifecycle_state = 7;  // what the production initializer writes for a new filespace (the slot and the catalog carry `online`)
      init.operation_uuid = r.request_uuid;  // creation_operation = the request
      init.writer_uuid = in.instance_uuid.is_nil() ? issue() : in.instance_uuid;
      init.policy_snapshot_uuid = kit.policy_snapshot_uuid;
      init.creator.transaction_uuid = {core::platform::UuidKind::transaction, session.txn};
      init.creator.local_id = transaction::mga::MakeLocalTransactionId(session.order);
      init.creator.scope = transaction::mga::TransactionScope::local_node;
      init.creation_utc_millis = NowNs() / 1000000;
      init.total_pages = total;
      init.member_stamp_first = true;
      init.reserved_bytes = bytes;
      const std::uint64_t image_bytes = std::max<std::uint64_t>(16ull * 1024 * 1024, 8ull * total * page_size);
      const auto built = db::InitializeNativeFilespaceOnOpenDevice(device, init, image_bytes, issuer);
      const bool closed = device.Close().ok();
      if (!built.ok()) {
        const bool size = built.error == db::NativeFilespaceInitializationError::invalid_capacity;
        return fail_physical(size ? C::initial_size_invalid : C::format_failed, static_cast<std::uint16_t>(built.error), 0);
      }
      if (!closed) return fail_physical(C::format_failed, 100, 0);
      page_zero_uuid = built.receipt->page_zero_uuid;  // the slot names the page zero the initializer wrote
    }
    SB_ADD_PHASE(FilespaceAddPhase::file_built);
    // S5 independent verify: a NEW read-only descriptor, page zero decoded and bound to this database/filespace
    {
      dk::FileDevice verify;
      if (!verify.Open(member_path.string(), dk::FileOpenMode::open_existing_read_only, dk::DatabaseFileOwnership::native_data_file).ok())
        return fail_physical(C::verify_failed, 1, errno);
      const auto zero = dk::ReadFilespacePageZeroFromOpenDevice(verify);
      (void)verify.Close();
      if (!zero.ok()) return fail_physical(C::verify_failed, 2, 0);
      const auto& b = zero.record->bootstrap;
      if (b.database_uuid != kit.database_uuid || b.filespace_uuid != filespace || b.page_size_profile_uuid != profile->uuid || b.filespace_role != r.role ||
          zero.record->total_pages != total)
        return fail_physical(C::verify_failed, 3, 0);
      page_zero_total = zero.record->total_pages;
    }
    SB_ADD_PHASE(FilespaceAddPhase::verified);
    if (in.cancel && in.cancel->load()) return fail_physical(C::cancelled, 0, 0);
    // a forced end of T (rollback, or commit with a replacement) ends the ADD here: the pointers never land in a replacement transaction
    if (!loop.IsTransactionLive(session.session, session.order, session.txn)) {
      out.cause = Cause::transaction_unknown;
      return fail_physical(C::transaction_ended_by_policy, 0, 0);
    }

    // S6-S9: the pointers + commit in ONE serialized loop step
    NativeDatabaseLoop::FilespacePublishRequest publish;
    publish.owner_key = session.session;
    publish.transaction_order = session.order;
    publish.transaction_uuid = session.txn;
    publish.locator_kind = r.locator_kind;  // NEW (P4b): the live admission reopens the member by its locator
    publish.locator_bytes.assign(r.locator_bytes.begin(), r.locator_bytes.end());
    std::uint32_t physical_id = 0;
    for (const auto& m : view.members) physical_id = std::max(physical_id, m.physical_id);
    for (const auto& s : view.slots) physical_id = std::max(physical_id, s.physical_filespace_id);
    ++physical_id;
    {
      auto& slot = publish.slot;
      slot.bootstrap = root_bootstrap;
      slot.bootstrap.filespace_uuid = filespace;
      slot.bootstrap.page_size_profile_uuid = profile->uuid;
      slot.bootstrap.page_size_bytes = page_size;
      slot.bootstrap.filespace_role = r.role;
      slot.bootstrap.lifecycle_state = 1;  // online: written ONCE in its final state
      slot.locator_uuid = locator;
      slot.page_zero_uuid = page_zero_uuid;
      slot.page_zero_generation = 1;
      slot.root_set_generation = 1;
      slot.total_pages = page_zero_total;
      slot.creation_request_uuid = r.request_uuid;
      slot.physical_filespace_id = physical_id;
      slot.state_generation = 1;
    }
    const Uuid event_uuid = issue();
    {
      auto& e = publish.event;
      e.event_uuid = event_uuid;
      e.row_uuid = issue();
      e.version_uuid = issue();
      e.engine_uuid = kit.engine_instance_uuid;
      e.event_time_utc_us = NowNs() / 1000;
      for (int i = 0; i < 8; ++i) e.new_pages.push_back({issue(), issue()});
    }
    {
      const auto decoded = cat::DecodeCatalogFilespaceRecord(view.primary_manifest.record.payload);
      if (!decoded.ok()) return fail_physical(C::catalog_write_failed, 1, 0);
      auto manifest = *decoded.record;
      manifest.filespace_uuid = {core::platform::UuidKind::filespace, filespace};
      manifest.filespace_role = r.role;
      manifest.first_filespace = manifest.startup_authority = manifest.catalog_persistence_owner = manifest.filespace_manifest_owner =
          manifest.recovery_evidence_owner = false;
      manifest.state = 1;
      manifest.physical_filespace_id = physical_id;
      manifest.lifecycle_generation = 1;
      manifest.page_size_profile_uuid = profile->uuid;
      manifest.locator_uuid = locator;
      manifest.shadow_of_uuid = {};
      manifest.creation_request_uuid = r.request_uuid;
      manifest.registered_txn = manifest.last_lifecycle_transaction = manifest.creator_transaction_number = session.order;
      const auto payload = cat::EncodeCatalogFilespaceRecord(manifest);
      if (!payload.ok()) return fail_physical(C::catalog_write_failed, 2, 0);
      const auto stamp = [&](cat::CatalogMetadataVersion& m, const cat::TypedUuid& object) {
        m.record.header.object_uuid = object;
        m.record.header.row_uuid = {core::platform::UuidKind::row, issue()};
        m.record.header.deleted = false;
        m.creator_transaction_uuid = {core::platform::UuidKind::transaction, session.txn};
        m.creator_local_transaction_id = session.order;
        m.definition_version = 1;
        m.audit_uuid = {core::platform::UuidKind::object, event_uuid};
      };
      db::CatalogInsertRow row;
      row.role = 1;
      row.metadata = view.primary_manifest;
      stamp(row.metadata, {core::platform::UuidKind::object, issue()});
      row.metadata.record.payload.assign(reinterpret_cast<const char*>(payload.bytes.data()), payload.bytes.size());
      row.row_uuid = row.metadata.record.header.row_uuid.value;
      row.version_uuid = issue();
      const auto manifest_object = row.metadata.record.header.object_uuid;
      publish.catalog.rows.push_back(std::move(row));
      // the names: ONE vector, one entry per supplied name (the first is the object's default; the first of each language is that language's default)
      const cat::TypedUuid vector_id{core::platform::UuidKind::object, issue()};
      db::CatalogInsertRow vrow;
      vrow.role = 2;
      vrow.metadata = view.vector_meta;
      stamp(vrow.metadata, vector_id);
      vrow.metadata.record.header.parent_uuid = manifest_object;
      vrow.metadata.record.payload.clear();
      auto vector = view.vector;
      vector.name_vector_uuid = vector_id;
      vector.object_uuid = manifest_object;
      vector.catalog_generation_id = vrow.metadata.catalog_generation;
      vrow.name = cat::CatalogNamePayload{vector};
      vrow.row_uuid = vrow.metadata.record.header.row_uuid.value;
      vrow.version_uuid = issue();
      publish.catalog.rows.push_back(std::move(vrow));
      std::vector<Uuid> languages_seen;
      for (std::size_t i = 0; i < r.names.size(); ++i) {
        const cat::TypedUuid entry_id{core::platform::UuidKind::object, issue()};
        db::CatalogInsertRow erow;
        erow.role = 2;
        erow.metadata = view.entry_meta;
        stamp(erow.metadata, entry_id);
        erow.metadata.record.header.parent_uuid = vector_id;
        erow.metadata.record.payload.clear();
        auto entry = view.entry;
        entry.name_entry_uuid = entry_id;
        entry.name_vector_uuid = vector_id;
        entry.object_uuid = manifest_object;
        entry.language_uuid = {entry.language_uuid.kind, r.names[i].language_uuid};
        entry.raw_name_text.assign(r.names[i].name.begin(), r.names[i].name.end());
        entry.default_for_object = i == 0;
        entry.default_for_language = std::find(languages_seen.begin(), languages_seen.end(), r.names[i].language_uuid) == languages_seen.end();
        languages_seen.push_back(r.names[i].language_uuid);
        entry.created_transaction_uuid = {core::platform::UuidKind::transaction, session.txn};
        entry.catalog_generation_id = erow.metadata.catalog_generation;
        erow.name = cat::CatalogNamePayload{entry};
        erow.row_uuid = erow.metadata.record.header.row_uuid.value;
        erow.version_uuid = issue();
        publish.catalog.rows.push_back(std::move(erow));
      }
      cat::CatalogFilespaceLocator l;
      l.locator_uuid = locator;
      l.filespace_uuid = filespace;
      l.locator_kind = r.locator_kind;
      l.locator_bytes.assign(r.locator_bytes.begin(), r.locator_bytes.end());
      l.locator_generation = 1;
      l.creator_transaction_number = session.order;
      const auto lp = cat::EncodeCatalogFilespaceLocator(l);
      if (!lp.ok()) return fail_physical(C::catalog_write_failed, 3, 0);
      db::CatalogInsertRow lrow;
      lrow.role = 1;
      lrow.metadata = view.primary_manifest;
      stamp(lrow.metadata, {core::platform::UuidKind::object, locator});
      lrow.metadata.object_subtype = cat::CatalogObjectSubtype::filespace_locator;
      lrow.metadata.record.payload.assign(reinterpret_cast<const char*>(lp.bytes.data()), lp.bytes.size());
      lrow.row_uuid = lrow.metadata.record.header.row_uuid.value;
      lrow.version_uuid = issue();
      publish.catalog.rows.push_back(std::move(lrow));
      for (int i = 0; i < 8; ++i) publish.catalog.new_pages.push_back({issue(), issue()});
    }
    {
      // the evidence of T: the request and the outcome (the loop adds the transaction/session fields and the commit seal)
      pg::AuditEntry e;
      e.event_time_utc_us = NowNs() / 1000;
      e.principal_uuid = in.actor.principal_uuid;
      e.agent_type_uuid = in.actor.agent_type_uuid;
      e.agent_instance_uuid = in.instance_uuid;
      e.run_uuid = r.request_uuid;
      e.subject_a_uuid = kit.filespace_uuid;
      e.subject_b_uuid = filespace;
      e.policy_uuid = kit.policy_snapshot_uuid;
      e.policy_generation = in.policy_generation;
      e.payload[1] = total;
      e.payload[2] = r.role;
      e.payload[3] = physical_id;
      e.payload[4] = page_size;
      auto requested = e;
      requested.kind = static_cast<std::uint16_t>(pg::AuditEntryKind::filespace_add_requested);
      auto outcome = e;
      outcome.kind = static_cast<std::uint16_t>(pg::AuditEntryKind::filespace_add_outcome);
      outcome.outcome = 1;
      outcome.payload[0] = static_cast<std::uint64_t>(C::add_completed);
      publish.evidence = {requested, outcome};
    }
    const auto published = loop.PublishFilespaceAdd(std::move(publish));
    using P = NativeDatabaseLoop::FilespacePublishError;
    if (!published.ok()) {
      if (published.error == P::commit_failed && !published.rolled_back) {
        // an uncertain commit: T may be committed: the file is NOT removed (the database is failed; the next open decides)
        end_session();
        out.code = C::commit_failed;
        out.detail = static_cast<std::uint16_t>(published.error);
        return out;
      }
      C code = C::catalog_write_failed;
      switch (published.error) {
        case P::transaction_not_live: code = C::transaction_ended_by_policy; out.cause = Cause::transaction_unknown; break;
        case P::directory_full: code = C::directory_full; break;
        case P::directory_unavailable: case P::directory_duplicate: case P::directory_write_failed: case P::cohort_declare_failed:
          code = C::directory_write_failed; break;
        case P::catalog_refused:
          code = published.catalog_error == db::CatalogVersionWriteError::write_conflict ||
                         published.catalog_error == db::CatalogVersionWriteError::duplicate_name
                     ? C::name_conflict
                     : C::catalog_write_failed;
          break;
        case P::evidence_failed: code = C::evidence_append_failed; break;
        case P::member_changed:
          // NEW (P4b, owner Q2 = 1): rolled back; the file now at the path is NOT the one this run made, so it is never unlinked.
          created = false;
          return fail_physical(C::verify_failed, published.member_change_detail, 0);
        case P::not_serving:
          // NEW (SU-1): the publish step's own gate refusal keeps its cause (detail 11, as a refused session open), never the generic one.
          if (published.transaction_error == NativeLoopTransactionError::write_gate_closed) return fail_physical(C::database_unavailable, 11, 0);
          code = C::database_unavailable;
          break;
        case P::database_failed: code = C::database_unavailable; break;
        default: code = C::catalog_write_failed; break;
      }
      return fail_physical(code, static_cast<std::uint16_t>(published.error), 0);
    }
    end_session();
    out.code = C::add_completed;
    out.state = 1;
    // OLD (P4a): out.admission = at_next_open. NEW (P4b): the publish step's admission (live, or the deferred cause; committed either way).
    out.admission = static_cast<db::FilespaceAdmission>(published.admission);
    out.admission_detail = published.admission_detail;
    out.admission_requested_bytes = published.admission_requested_bytes;  // P5a-1 (SB_OPEN_STAGE_MODEL)
    out.admission_available_bytes = published.admission_available_bytes;
    if (out.admission != db::FilespaceAdmission::live) out.os_error = published.os_error;
    out.total_pages = page_zero_total;
    return out;
  } catch (...) {
    out.code = C::database_unavailable;
    out.detail = 999;
    return out;
  }
}

}  // namespace scratchbird::server
