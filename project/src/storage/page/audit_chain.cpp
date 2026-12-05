// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "audit_chain.hpp"

#include "careful_chain_support.hpp"

#include <algorithm>
#include <chrono>
#include <map>
#include <new>
#include <set>

namespace scratchbird::storage::page {
namespace {
namespace disk = scratchbird::storage::disk;
using scratchbird::core::platform::LoadLittle64;
using scratchbird::core::platform::StoreLittle64;
using C = AuditChainCode;

bool IsZero(const AuditHash& h) { return std::all_of(h.begin(), h.end(), [](byte b) { return b == 0; }); }
bool AllZero(std::span<const byte> b) { return std::all_of(b.begin(), b.end(), [](byte x) { return x == 0; }); }
}  // namespace

void PackAuditSealPayload(u64 count, u64 first_ordinal, u64 last_ordinal, const AuditHash& last_hash, std::array<u64, 16>& payload) noexcept {
  payload.fill(0);
  payload[0] = count;
  payload[1] = first_ordinal;
  payload[2] = last_ordinal;
  for (std::size_t i = 0; i < 4; ++i) payload[3 + i] = LoadLittle64(last_hash.data() + 8 * i);
}

// ------------------------------------------------------------------------------------------------- the walk

AuditWalkResult WalkAuditChain(disk::CarefulWriteSink& sink, const AuditChainBinding& binding, AuditEntryVisitor* visitor,
                               AuditMerkleAccumulator* tail_accumulator) noexcept {
  AuditWalkResult r;
  const auto fail = [&](C code, u64 page, u64 ordinal = 0, std::optional<u32> slot = std::nullopt) {
    r.error = code;
    r.failing_page = page;
    r.failing_ordinal = ordinal;
    r.failing_slot = slot;
    return r;
  };
  try {
    const auto* profile = disk::FindCanonicalFilespacePageProfile(binding.page_size_profile_uuid);
    if (!profile || binding.first_page == 0) return fail(C::page_geometry_invalid, binding.first_page);
    const u32 P = profile->page_size_bytes;
    const u32 slots = AuditChainSlotsPerPage(P);
    if (!slots) return fail(C::page_geometry_invalid, binding.first_page);
    std::vector<byte> buffer(P);
    AuditMerkleAccumulator acc;
    AuditHash prev_hash{}, prev_page_root{};
    u64 page = binding.first_page, sequence = 0, count = 0;
    while (page != 0) {
      if (r.pages.size() >= binding.maximum_chain_pages) return fail(C::chain_too_long, page, count);
      const auto io = sink.ReadAt(page * P, buffer);
      if (!io.ok() || io.bytes_transferred != P) {
        r.io_failure = true;
        return fail(C::read_io_failed, page, count);
      }
      disk::NativeCommonPageHeaderBinding expected;
      expected.filespace = {binding.database_uuid, binding.filespace_uuid, binding.page_size_profile_uuid};
      expected.page_number = page;
      expected.page_generation = sequence == 0 ? binding.first_page_generation : 1;
      expected.page_type = kAuditChainPageType;
      const auto decoded = DecodeAuditChainPage(buffer, &expected);
      if (!decoded.ok()) return fail(decoded.error, page, count, decoded.slot);
      const auto& v = *decoded.view;
      if (v.chain_uuid != binding.chain_uuid) return fail(C::chain_uuid_mismatch, page, count);
      if (v.sequence != sequence) return fail(C::link_invalid, page, count);
      if (sequence == 0) {
        if (!IsZero(v.prev_page_root) || !IsZero(v.prev_page_last_entry_hash)) return fail(C::page_root_mismatch, page, count);
      } else {
        if (v.prev_page_root != prev_page_root) return fail(C::page_root_mismatch, page, count);
        if (v.prev_page_last_entry_hash != prev_hash) return fail(C::page_last_hash_mismatch, page, count);
      }
      acc.Reset();
      for (u32 slot = 0; slot < v.used; ++slot) {
        const auto entry = AuditEntryAt(v, slot);
        if (!entry) return fail(C::entry_checksum_invalid, page, count, slot);
        if (entry->prev_entry_hash != prev_hash) return fail(C::prev_hash_mismatch, page, count, slot);
        if (count == 0) {
          if (entry->kind != static_cast<u16>(AuditEntryKind::genesis) || !IsZero(entry->prev_entry_hash))
            return fail(C::genesis_invalid, page, count, slot);
          if (binding.anchor_genesis_hash && *binding.anchor_genesis_hash != entry->entry_hash)
            return fail(C::anchor_genesis_mismatch, page, count, slot);
        } else if (entry->kind == static_cast<u16>(AuditEntryKind::genesis)) {
          return fail(C::genesis_invalid, page, count, slot);
        }
        if (!acc.Add(entry->entry_hash)) {
          r.io_failure = true;
          return fail(C::append_io_failed, page, count, slot);
        }
        prev_hash = entry->entry_hash;
        ++count;
        if (visitor) visitor->Visit(*entry, page, slot);
      }
      r.torn_tail = v.torn_slot.has_value();
      r.pages.push_back(page);
      r.head.tail_page = page;
      r.head.tail_used = v.used;
      if (v.next_page == 0) break;
      const auto root = acc.Root();  // a page with a successor is full, so it has entries
      if (!root) return fail(C::link_invalid, page, count);
      prev_page_root = *root;
      page = v.next_page;
      ++sequence;
    }
    if (count == 0) return fail(C::genesis_missing, binding.first_page, 0);
    r.head.entries = count;
    r.head.last_hash = prev_hash;
    r.head.pages = r.pages.size();
    if (tail_accumulator) *tail_accumulator = acc;
    r.error = C::none;
    return r;
  } catch (const std::bad_alloc&) {
    r.io_failure = true;
    return fail(C::read_io_failed, 0);
  } catch (...) {
    r.io_failure = true;
    return fail(C::read_io_failed, 0);
  }
}

// ------------------------------------------------------------------------------------------------- the chain

std::size_t AuditChain::PendingAcquire(u64 page) noexcept {
  for (std::size_t i = 0; i < kPendingSlots; ++i) {
    u64 expected = 0;
    if (pending_[i].compare_exchange_strong(expected, page, std::memory_order_acq_rel)) return i;
  }
  return kPendingSlots;  // all busy (cannot happen: at most a preparer and an inline allocator overlap); the write would be refused, never misrouted
}

AuditChain::AuditChain(const AuditChainBinding& binding) noexcept : binding_(binding) {
  const auto* profile = disk::FindCanonicalFilespacePageProfile(binding.page_size_profile_uuid);
  if (profile && !binding.chain_uuid.is_nil() && !binding.database_uuid.is_nil() && binding.first_page != 0 &&
      AuditChainSlotsPerPage(profile->page_size_bytes) != 0) {
    page_size_ = profile->page_size_bytes;
    slots_ = AuditChainSlotsPerPage(page_size_);
  }
}

AuditChainHead AuditChain::head() const {
  std::lock_guard lock(mutex_);
  return head_;
}

bool AuditChain::SpareNeeded() const noexcept {
  if (!loaded() || failed() || damaged() || has_spare() || binding_.read_only_database) return false;
  const u32 used = tail_used_.load(std::memory_order_acquire);
  return slots_ - used <= 1;
}

bool AuditChain::OwnsExtent(u64 offset, u64 length) const noexcept {
  if (!page_size_ || length == 0 || length > page_size_) return false;
  const u64 first = offset / page_size_, last = (offset + length - 1) / page_size_;
  if (first != last) return false;
  const u64 tail = tail_page_.load(std::memory_order_acquire), spare = spare_page_.load(std::memory_order_acquire);
  if ((tail != 0 && first == tail) || (spare != 0 && first == spare)) return true;
  for (const auto& slot : pending_)
    if (slot.load(std::memory_order_acquire) == first && first != 0) return true;
  return false;
}

AuditWalkResult AuditChain::Load(disk::CarefulWriteSink& sink) noexcept {
  std::lock_guard lock(mutex_);
  loaded_.store(false, std::memory_order_release);
  if (!page_size_) {
    AuditWalkResult r;
    r.error = C::page_geometry_invalid;
    return r;
  }
  AuditMerkleAccumulator acc;
  auto walked = WalkAuditChain(sink, binding_, nullptr, &acc);
  if (!walked.ok()) {
    if (!walked.io_failure) damaged_.store(true, std::memory_order_release);
    return walked;
  }
  head_ = walked.head;
  accumulator_ = acc;
  tail_sequence_ = walked.pages.size() - 1;
  tail_sequence_atomic_.store(tail_sequence_, std::memory_order_release);
  {
    std::lock_guard spare_lock(spare_mutex_);
    spare_.reset();
    spare_page_.store(0, std::memory_order_release);
  }
  tail_page_.store(head_.tail_page, std::memory_order_release);
  tail_used_.store(head_.tail_used, std::memory_order_release);
  failed_.store(false, std::memory_order_release);
  damaged_.store(false, std::memory_order_release);
  loaded_.store(true, std::memory_order_release);
  return walked;
}

std::vector<byte> AuditChain::UnitZero(const Spare& spare, const AuditHash& root, const AuditHash& last) const {
  AuditPageFormat f;
  f.header = spare.header;
  f.chain_uuid = binding_.chain_uuid;
  f.sequence = spare.sequence;
  f.prev_page_root = root;
  f.prev_page_last_entry_hash = last;
  std::vector<byte> image(page_size_);
  if (FormatAuditChainPage(f, image) != C::none) return {};
  image.resize(512);
  return image;
}

// Allocates one page system-owned (it may use the reserve), formats it empty and UNSEALED (prev root / last hash zero), durable; nothing
// reaches it until a boundary links it. The mechanics are those of GrowChainByOnePage minus the link.
C AuditChain::AllocateSpare(disk::CarefulWriteSink& sink, u64 sequence, Spare& out) noexcept {
  try {
    if (!binding_.allocation_root || !binding_.issuer) return C::append_no_space;
    std::optional<AllocationMapChain::LoadResult> loaded;
    std::optional<AllocationMapIndex::Session> session;
    const AllocationMapBinding alloc_binding{binding_.database_uuid, *binding_.allocation_root};
    if (binding_.allocation_index) {
      session.emplace(binding_.allocation_index->Begin(sink, alloc_binding));
      if (!session->ok()) return session->error() == AllocationWriteError::io_failure ? C::append_io_failed : C::append_no_space;
    } else {
      loaded.emplace(AllocationMapChain::Load(sink, alloc_binding));
      if (!loaded->ok()) return loaded->error == AllocationWriteError::io_failure ? C::append_io_failed : C::append_no_space;
    }
    const auto page_id = binding_.issuer->Issue(scratchbird::core::platform::UuidKind::page);
    const auto allocation_id = binding_.issuer->Issue(scratchbird::core::platform::UuidKind::object);
    if (!page_id.ok() || !allocation_id.ok()) return C::append_no_space;
    disk::CarefulWritePlan plan;
    PageAllocationRequest request{kAuditChainPageType, binding_.chain_uuid, page_id.value->value, allocation_id.value->value, {}, 0};
    request.system_owned = true;
    const auto planned = session ? session->PlanAllocate(plan, request) : (*loaded).chain->PlanAllocate(plan, request);
    if (!planned.ok()) return C::append_no_space;
    const disk::NativeCommonPageHeader header{page_size_, kAuditChainPageType, binding_.database_uuid, binding_.filespace_uuid,
                                              page_id.value->value, planned.page_number, 1, 0, binding_.page_size_profile_uuid};
    AuditPageFormat f;
    f.header = header;
    f.chain_uuid = binding_.chain_uuid;
    f.sequence = sequence;
    std::vector<byte> image(page_size_);
    if (FormatAuditChainPage(f, image) != C::none) return C::page_geometry_invalid;
    // The page being allocated is the chain's for the duration of the plan (the management write scope admits its image write).
    const std::size_t pending_slot = PendingAcquire(planned.page_number);
    struct Pending {
      AuditChain& chain;
      std::size_t slot;
      ~Pending() { chain.PendingRelease(slot); }
    } pending{*this, pending_slot};
    const auto page_node = plan.Add(planned.page_number * page_size_, image);
    if (!page_node.ok() || plan.Before(planned.last_node, page_node.node) != disk::CarefulWriteError::none) return C::append_io_failed;
    bool record_written = false;
    bool failed = false;
    if (planned.record_first()) {
      disk::CarefulWritePlan first;
      if (!PlanAllocationRecordFirst(first, planned).ok()) return C::append_io_failed;
      TransactionWriterOutcome record;
      const bool wrote = detail::RunChainPlan(first, sink, binding_.barrier_policy, record, failed);
      record_written = record.writes > 0;
      if (!wrote) {
        if (failed) failed_.store(true, std::memory_order_release);
        return C::append_io_failed;
      }
    }
    TransactionWriterOutcome outcome;
    const bool ran = detail::RunChainPlan(plan, sink, binding_.barrier_policy, outcome, failed);
    if (!ran) {
      if (failed || record_written) failed_.store(true, std::memory_order_release);
      return C::append_io_failed;
    }
    if (session) session->Commit(planned);
    out.page = planned.page_number;
    out.sequence = sequence;
    out.header = header;
    return C::none;
  } catch (...) {
    return C::append_no_space;
  }
}

AuditPrepareResult AuditChain::PrepareSpare(disk::CarefulWriteSink& sink) noexcept {
  AuditPrepareResult r;
  if (!loaded() || damaged() || failed()) {
    r.error = C::failed_closed;
    return r;
  }
  if (binding_.read_only_database) {
    r.error = C::append_denied;
    return r;
  }
  if (has_spare()) {
    r.prepared = true;
    r.page = spare_page_.load(std::memory_order_acquire);
    return r;
  }
  bool expected = false;
  if (!preparing_.compare_exchange_strong(expected, true)) return r;  // another preparer is at work
  Spare spare;
  const C code = AllocateSpare(sink, tail_sequence_atomic_.load(std::memory_order_acquire) + 1, spare);
  if (code == C::none) {
    std::lock_guard spare_lock(spare_mutex_);
    spare_ = spare;
    spare_page_.store(spare.page, std::memory_order_release);
    r.prepared = true;
    r.page = spare.page;
  }
  r.error = code;
  preparing_.store(false, std::memory_order_release);
  return r;
}

AuditAppendResult AuditChain::Append(disk::CarefulWriteSink& sink, const AuditAppendRequest& request) noexcept {
  AuditAppendResult res;
  const auto refuse = [&](C code) {
    res.error = code;
    return res;
  };
  if (!page_size_) return refuse(C::append_invalid_request);
  try {
    {
      const auto wait_started = std::chrono::steady_clock::now();
      mutex_.Acquire(request.management);
      std::lock_guard<AuditChainLock> lock(mutex_, std::adopt_lock);
      const auto held_from = std::chrono::steady_clock::now();
      const auto bump = [](std::atomic<std::uint64_t>& slot, std::uint64_t value) {
        std::uint64_t seen = slot.load(std::memory_order_relaxed);
        while (value > seen && !slot.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {}
      };
      bump(max_lock_wait_us_, static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(held_from - wait_started).count()));
      appends_.fetch_add(1, std::memory_order_relaxed);
      struct HoldTimer {
        std::atomic<std::uint64_t>& slot;
        std::chrono::steady_clock::time_point from;
        ~HoldTimer() {
          const auto us = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - from).count());
          std::uint64_t seen = slot.load(std::memory_order_relaxed);
          while (us > seen && !slot.compare_exchange_weak(seen, us, std::memory_order_relaxed)) {}
        }
      } hold_timer{max_hold_us_, held_from};
      if (failed_.load(std::memory_order_acquire) || damaged_.load(std::memory_order_acquire)) return refuse(C::failed_closed);
      if (binding_.read_only_database) return refuse(C::append_denied);
      if (!loaded_.load(std::memory_order_acquire)) return refuse(C::append_invalid_request);
      AuditEntry entry = request.entry;
      if (!IsKnownAuditEntryKind(entry.kind) || entry.kind == static_cast<u16>(AuditEntryKind::genesis) || entry.event_time_utc_us == 0 ||
          entry.signature_alg != 0)
        return refuse(C::append_invalid_request);
      if (entry.entry_uuid.is_nil()) {
        if (!binding_.issuer) return refuse(C::append_invalid_request);
        const auto id = binding_.issuer->Issue(scratchbird::core::platform::UuidKind::object);
        if (!id.ok()) return refuse(C::append_invalid_request);
        entry.entry_uuid = id.value->value;
      }
      entry.ordinal = head_.entries;
      entry.prev_entry_hash = head_.last_hash;
      std::array<byte, kAuditEntryBytes> bytes{};
      if (const auto code = EncodeAuditEntry(entry, std::span<byte, kAuditEntryBytes>(bytes)); code != C::none) return refuse(code);
      AuditHash hash;
      std::copy_n(bytes.begin() + 416, 32, hash.begin());
      res.ordinal = entry.ordinal;
      res.entry_hash = hash;

      const u32 used = head_.tail_used;
      const bool boundary = used == slots_;
      disk::CarefulWritePlan plan;
      std::array<byte, 512> preimage{};
      std::array<byte, 512> old_unit{}, old_unit_linked{};
      std::vector<byte> sealed, unsealed;
      std::size_t boundary_pending_slot = kPendingSlots;
      struct PendingGuard {
        AuditChain& chain;
        std::size_t& slot;
        ~PendingGuard() { chain.PendingRelease(slot); }
      } pending_guard{*this, boundary_pending_slot};
      Spare spare;
      bool spare_prepared = false;
      const auto read_unit = [&](u64 offset, std::array<byte, 512>& out) {
        const auto io = sink.ReadAt(offset, std::span<byte>(out));
        return io.ok() && io.bytes_transferred == 512;
      };
      if (!boundary) {
        const u64 offset = head_.tail_page * page_size_ + kAuditChainEntriesOffset + 512ull * used;
        if (!read_unit(offset, preimage)) return refuse(C::read_io_failed);
        // The slot must hold nothing or a torn write; a complete entry here means the file changed underneath us.
        if (DecodeAuditEntry(preimage).status == AuditEntryStatus::ok) {
          failed_.store(true, std::memory_order_release);
          return refuse(C::append_io_failed);
        }
        if (!plan.Add(offset, bytes, std::span<const byte>(preimage)).ok()) return refuse(C::append_io_failed);
      } else {
        {
          std::lock_guard spare_lock(spare_mutex_);
          if (spare_ && spare_->sequence == tail_sequence_ + 1) {
            spare = *spare_;
            spare_prepared = true;
          }
        }
        if (!spare_prepared) {
          // No spare (or a stale one): allocate inline, system-owned, so evidence is never dropped for want of a prepared page.
          if (const auto code = AllocateSpare(sink, tail_sequence_ + 1, spare); code != C::none) return refuse(code);
          boundary_pending_slot = PendingAcquire(spare.page);  // the boundary plan writes it; released by `pending_guard`
        }
        const auto root = accumulator_.Root();
        if (!root) return refuse(C::append_io_failed);
        sealed = UnitZero(spare, *root, head_.last_hash);
        unsealed = UnitZero(spare, AuditHash{}, AuditHash{});
        if (sealed.size() != 512 || unsealed.size() != 512) return refuse(C::page_geometry_invalid);
        const u64 old_offset = head_.tail_page * page_size_;
        if (!read_unit(old_offset, old_unit)) return refuse(C::read_io_failed);
        old_unit_linked = old_unit;
        if (LoadLittle64(old_unit.data() + kAuditChainLinkOffset) != 0) {
          failed_.store(true, std::memory_order_release);
          return refuse(C::append_io_failed);
        }
        StoreLittle64(old_unit_linked.data() + kAuditChainLinkOffset, spare.page);
        const u64 new_offset = spare.page * page_size_;
        const std::array<byte, 512> zero{};
        const auto seal = plan.Add(new_offset, sealed, std::span<const byte>(unsealed));
        const auto link = plan.Add(old_offset, old_unit_linked, std::span<const byte>(old_unit));
        const auto first = plan.Add(new_offset + kAuditChainEntriesOffset, bytes, std::span<const byte>(zero));
        if (!seal.ok() || !link.ok() || !first.ok() || plan.Before(seal.node, link.node) != disk::CarefulWriteError::none ||
            plan.Before(link.node, first.node) != disk::CarefulWriteError::none)
          return refuse(C::append_io_failed);
      }
      TransactionWriterOutcome outcome;
      bool failed = false;
      const auto plan_from = std::chrono::steady_clock::now();
      const bool ran = detail::RunChainPlan(plan, sink, binding_.barrier_policy, outcome, failed);
      bump(max_plan_us_, static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - plan_from).count()));
      res.writes = outcome.writes;
      res.syncs = outcome.syncs;
      if (!ran) {
        if (failed) failed_.store(true, std::memory_order_release);
        return refuse(C::append_io_failed);
      }
      // Durable (written and synced): only now is the head published.
      bool accumulated = true;
      if (boundary) {
        accumulator_.Reset();
        accumulated = accumulator_.Add(hash);
        ++tail_sequence_;
        tail_sequence_atomic_.store(tail_sequence_, std::memory_order_release);
        ++head_.pages;
        head_.tail_page = spare.page;
        head_.tail_used = 1;
        {
          std::lock_guard spare_lock(spare_mutex_);
          spare_.reset();
          spare_page_.store(0, std::memory_order_release);
        }
        tail_page_.store(spare.page, std::memory_order_release);
        res.boundary_crossed = true;
        res.spare_was_prepared = spare_prepared;
      } else {
        accumulated = accumulator_.Add(hash);
        ++head_.tail_used;
      }
      ++head_.entries;
      head_.last_hash = hash;
      tail_used_.store(head_.tail_used, std::memory_order_release);
      if (!accumulated) {  // the durable chain is right; the in-memory accumulator is not: stop appending
        failed_.store(true, std::memory_order_release);
        return refuse(C::append_io_failed);
      }
      res.error = C::none;
    }
    // Outside the chain mutex: ask the management side for a spare when the tail is nearly full.
    if (SpareNeeded())
      if (auto* sink_request = sink_.load(std::memory_order_acquire)) sink_request->PostSpareRequest();
    return res;
  } catch (...) {
    failed_.store(true, std::memory_order_release);
    return refuse(C::append_io_failed);
  }
}

// ------------------------------------------------------------------------------------------------- the verifier

namespace {
struct TxnInfo {
  u64 count = 0, first = 0, last = 0;  // the transaction's non-seal entries so far
  AuditHash last_hash{};
  AuditTxnClass klass = AuditTxnClass::none;
  bool sealed = false;
  u64 seal_ordinal = 0, seal_count = 0, seal_first = 0, seal_last = 0;
  AuditHash seal_hash{};
  // what the entries amounted to at the moment of the seal
  u64 at_seal_count = 0, at_seal_first = 0, at_seal_last = 0;
  AuditHash at_seal_hash{};
};
class VerifyVisitor final : public AuditEntryVisitor {
 public:
  VerifyVisitor(const AuditVerifyOptions& options, AuditVerifyReport& report) : options_(options), report_(report) {}
  void Visit(const AuditEntry& e, u64 page, u32) noexcept override {
    try {
      AuditTxnClass klass = AuditTxnClass::none;
      if (!e.transaction_uuid.is_nil()) {
        klass = options_.resolver ? options_.resolver->Classify(e.transaction_uuid, e.transaction_order) : AuditTxnClass::unknown;
        if (klass == AuditTxnClass::unknown && options_.resolver) report_.findings.push_back({C::txn_unresolved, e.ordinal, page});
        if (klass == AuditTxnClass::rolled_back) report_.findings.push_back({C::info_entry_txn_rolled_back, e.ordinal, page});
        auto& t = txns[e.transaction_uuid];
        t.klass = klass;
        // SB_AUDIT_EVIDENCE_REQUESTED_NO_OUTCOME (audit P3): a growth request is paired with its outcome by the run UUID (growth_requested kind 17; outcomes kinds
        // 18..20: completed, refused, quarantined; growth_reconciled 21 is not an outcome). A request with no outcome is INFORMATION (a crash or an evidence gap),
        // never an error and never hidden.
        if (e.kind == static_cast<u16>(AuditEntryKind::growth_requested)) {
          auto& r = runs[e.run_uuid];
          if (r.requested_ordinal == kNoOrdinal) r.requested_ordinal = e.ordinal, r.requested_page = page;
        } else if (e.kind >= static_cast<u16>(AuditEntryKind::growth_completed) && e.kind <= static_cast<u16>(AuditEntryKind::growth_quarantined)) {
          runs[e.run_uuid].outcome_seen = true;
        }
        if (e.kind == static_cast<u16>(AuditEntryKind::commit_seal)) {
          t.sealed = true;
          t.seal_ordinal = e.ordinal;
          t.seal_count = e.payload[0];
          t.seal_first = e.payload[1];
          t.seal_last = e.payload[2];
          for (std::size_t i = 0; i < 4; ++i) StoreLittle64(t.seal_hash.data() + 8 * i, e.payload[3 + i]);
          t.at_seal_count = t.count;
          t.at_seal_first = t.first;
          t.at_seal_last = t.last;
          t.at_seal_hash = t.last_hash;
        } else if (e.kind != static_cast<u16>(AuditEntryKind::genesis)) {
          // The genesis entry is written by the create itself (pre-security, one construction transaction) and is never sealed: it is not part of any seal's summary.
          if (t.count == 0) t.first = e.ordinal;
          ++t.count;
          t.last = e.ordinal;
          t.last_hash = e.entry_hash;
        }
      }
      ++report_.class_count[static_cast<std::size_t>(klass)];
      if (options_.collect_entries) report_.entries.push_back({e.ordinal, e.kind, e.transaction_uuid, klass});
      if (e.flags & kAuditFlagPayloadEvicted) report_.findings.push_back({C::info_payload_evicted, e.ordinal, page});
    } catch (...) {
      failed = true;
    }
  }
  std::map<Uuid, TxnInfo> txns;
  static constexpr u64 kNoOrdinal = ~u64{0};
  struct RunInfo {
    u64 requested_ordinal = kNoOrdinal, requested_page = 0;
    bool outcome_seen = false;
  };
  std::map<Uuid, RunInfo> runs;
  bool failed = false;

 private:
  const AuditVerifyOptions& options_;
  AuditVerifyReport& report_;
};
}  // namespace

AuditVerifyReport VerifyAuditChain(disk::CarefulWriteSink& sink, const AuditChainBinding& binding, const AuditVerifyOptions& options) noexcept {
  AuditVerifyReport report;
  try {
    VerifyVisitor visitor(options, report);
    report.walk = WalkAuditChain(sink, binding, &visitor, nullptr);
    report.limits = {AuditVerifyLimit::total_rewrite_undetectable, AuditVerifyLimit::tail_truncation_within_page, AuditVerifyLimit::no_signature};
    const auto error = [&](C code, u64 ordinal, u64 page) {
      if (report.first_error == C::none) report.first_error = code;
      report.findings.push_back({code, ordinal, page});
    };
    if (!report.walk.ok()) error(report.walk.error, report.walk.failing_ordinal, report.walk.failing_page);
    // Findings recorded by the visitor that are errors (unresolved transactions) decide the first error too.
    for (const auto& f : report.findings)
      if (report.first_error == C::none && f.code == C::txn_unresolved) report.first_error = C::txn_unresolved;
    if (visitor.failed) error(C::append_io_failed, 0, 0);
    if (report.walk.ok()) {
      // Seals against the entries they summarise; a committed transaction without a seal when seals are required.
      for (const auto& [id, t] : visitor.txns) {
        (void)id;
        if (t.sealed) {
          if (t.seal_count != t.at_seal_count || t.seal_first != t.at_seal_first || t.seal_last != t.at_seal_last || t.seal_hash != t.at_seal_hash)
            error(C::seal_mismatch, t.seal_ordinal, 0);
        } else if (options.require_seals && t.klass == AuditTxnClass::committed && t.count > 0) {
          error(C::seal_missing, t.first, 0);
        }
      }
      // A growth request whose outcome never arrived (information, in ordinal order of the requests).
      {
        std::vector<std::pair<u64, u64>> unpaired;
        for (const auto& [id, r] : visitor.runs) {
          (void)id;
          if (r.requested_ordinal != VerifyVisitor::kNoOrdinal && !r.outcome_seen) unpaired.emplace_back(r.requested_ordinal, r.requested_page);
        }
        std::sort(unpaired.begin(), unpaired.end());
        for (const auto& [ordinal, page] : unpaired) report.findings.push_back({C::info_requested_no_outcome, ordinal, page});
      }
      // Chain-owned pages the walk never reached.
      if (options.chain_owned_pages) {
        std::set<u64> reached(report.walk.pages.begin(), report.walk.pages.end());
        const auto* profile = disk::FindCanonicalFilespacePageProfile(binding.page_size_profile_uuid);
        std::vector<byte> buffer(profile ? profile->page_size_bytes : 0);
        for (const u64 page : *options.chain_owned_pages) {
          if (reached.count(page) || !profile) continue;
          const auto io = sink.ReadAt(page * profile->page_size_bytes, buffer);
          if (!io.ok() || io.bytes_transferred != buffer.size()) {
            error(C::read_io_failed, 0, page);
            continue;
          }
          const auto d = DecodeAuditChainPage(buffer);
          if (d.ok() && d.view->chain_uuid == binding.chain_uuid && d.view->used == 0 && !d.view->torn_slot)
            report.findings.push_back({C::info_orphan_page, 0, page});
          else
            error(C::page_unreached, d.slot ? d.view ? d.view->first_ordinal + *d.slot : 0 : (d.ok() ? d.view->first_ordinal : 0), page);
        }
      }
      if (report.walk.torn_tail) report.findings.push_back({C::info_torn_tail_ignored, 0, report.walk.head.tail_page});
    }
  } catch (...) {
    if (report.first_error == C::none) report.first_error = C::read_io_failed;
  }
  return report;
}

}  // namespace scratchbird::storage::page
