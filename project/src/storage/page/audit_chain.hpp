// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "allocation_map_index.hpp"
#include "audit_chain_page.hpp"
#include "careful_write.hpp"
#include "filespace_page_zero.hpp"
#include "management_port.hpp"
#include "node_uuid_issuer.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string_view>
#include <vector>

namespace scratchbird::storage::page {

// SEARCH_KEY: SB_AUDIT_CHAIN
// Durable writers P2 (owner 2026-12-04; design 2027-01-27-audit-p0-p2/design-writer-threading.md). The audit chain of SBAUDC01 pages
// (page type 0x0518), its ONE in-memory authority, its writer, its open-time walk and its verifier.
//
// ONE AUTHORITY. This object is the only authority for the chain's head (count, last hash), tail page and fill, the tail page's
// Merkle accumulator, the prepared spare page and the `failed` latch. It is re-derived at open by Load (a streaming walk, O(entries),
// one page image of scratch, writes nothing). It is advanced only AFTER a write and its sync succeeded (publication).
//
// WRITERS. Every writer, whatever thread and whatever descriptor, calls Append with the sink of its own descriptor: an agent or
// management thread its ManagementPort, the loop its hosted sink, a user path its caller's sink. The serialized section (the chain
// mutex) is exactly: assign ordinal + hash link, write the 512-byte entry unit, sync, publish the head. At a page boundary the same
// section also seals the spare page's header unit and links the old tail (each durable before the next). Everything heavy is OFF that
// path: PrepareSpare (allocation + formatting of the next page, system-owned) runs on the management side under no chain lock, and the
// per-page Merkle root comes from the accumulator (no page read). Why the entry write and its sync sit INSIDE the section: two
// hash-linked units written out of order and a crash would leave slot N+1 durable while slot N is empty (SLOT_AFTER_EMPTY, a
// corruption, not a torn tail); the order write, sync, publish is the durable-before-cited rule, the same rule growth keeps for its
// serialized publication steps. Readers (the verifier, the oracle) take no lock and apply the torn-tail rule.
//
// FAIL-CLOSED. A chain that cannot append refuses with a typed AuditChainCode: append_no_space (allocation refused even from the reserve),
// append_io_failed (a write or sync failed: the chain LATCHES `failed` and refuses every later append until reopen), failed_closed (the
// latch, or a chain found damaged at open), append_denied (read-only database). There is no queue, so no busy refusal exists.
//
// INVARIANT (pages): every page but the last is full; the last page may be partly filled or EMPTY (an empty linked tail is legal).

using scratchbird::core::platform::byte;
using scratchbird::core::platform::u16;
using scratchbird::core::platform::u32;
using scratchbird::core::platform::u64;
using scratchbird::core::platform::Uuid;

// The reserve floor (pages) the audit chain's reserve rule needs: one evidence run may allocate a chain page, a ledger page and two TIP pages (4 pages worst
// case, design 3.4), and the floor adds headroom (policy data `audit.reserve_floor_pages`, provisional). Applied to the allocation index at open.
inline constexpr std::uint64_t kAuditReserveFloorPages = 8;

struct AuditChainBinding {
  Uuid database_uuid, chain_uuid, filespace_uuid, page_size_profile_uuid;
  u64 first_page = 0;
  u64 first_page_generation = 1;
  bool read_only_database = false;
  scratchbird::storage::disk::CarefulWriteBarrierPolicy barrier_policy =
      scratchbird::storage::disk::CarefulWriteBarrierPolicy::trust_forced_writes;
  std::size_t maximum_chain_pages = std::size_t{1} << 20;
  // Page allocation (chain growth): page-zero root kind 3 and the issuer of the new pages' identities. Absent: no growth (a full chain
  // refuses append_no_space).
  std::optional<scratchbird::storage::disk::FilespaceRootReference> allocation_root;
  scratchbird::core::uuid::StandaloneUuidV7Issuer* issuer = nullptr;
  AllocationMapIndex* allocation_index = nullptr;
  // From the anchor row: the genesis entry hash the walk must find at ordinal 0 (absent: not checked).
  std::optional<AuditHash> anchor_genesis_hash;
};

struct AuditChainHead {
  u64 entries = 0;          // count; the last ordinal is entries - 1
  AuditHash last_hash{};
  u64 pages = 0;
  u64 tail_page = 0;
  u32 tail_used = 0;
  bool operator==(const AuditChainHead&) const = default;
};

enum class AuditTxnClass : std::uint8_t { none, committed, rolled_back, in_flight, unknown };
constexpr std::string_view AuditTxnClassName(AuditTxnClass c) noexcept {
  switch (c) {
    case AuditTxnClass::none: return "none";
    case AuditTxnClass::committed: return "committed";
    case AuditTxnClass::rolled_back: return "rolled_back";
    case AuditTxnClass::in_flight: return "in_flight";
    case AuditTxnClass::unknown: return "unknown";
  }
  return "";
}
// Caller-supplied transaction state (the TIP): resolved through the transaction ORDER, then the UUID is checked against the header's;
// a mismatch is `unknown`. Thread-safe and read-only.
class AuditTxnResolver {
 public:
  virtual ~AuditTxnResolver() = default;
  virtual AuditTxnClass Classify(const Uuid& transaction_uuid, u64 transaction_order) const noexcept = 0;
};

// What a chain walk found (shared by Load and Verify).
struct AuditWalkResult {
  AuditChainCode error = AuditChainCode::none;  // the first structural failure (none = a readable chain)
  bool io_failure = false;                      // error set because a read failed
  u64 failing_page = 0, failing_ordinal = 0;
  std::optional<u32> failing_slot;
  AuditChainHead head;
  bool torn_tail = false;
  std::vector<u64> pages;  // page numbers in chain order
  bool ok() const noexcept { return error == AuditChainCode::none; }
};

struct AuditAppendRequest {
  // kind, event_time_utc_us (non-zero), flags, outcome, transaction/session/principal/agent/run/subject/diagnostic/policy ids, payload.
  // The chain sets ordinal, prev_entry_hash, entry_hash and, when nil, entry_uuid (from the binding's issuer).
  AuditEntry entry;
  // True for a management/agent thread's append: it yields the chain mutex to any waiting user-path append (see AuditChainLock).
  bool management = false;
};
struct AuditAppendResult {
  AuditChainCode error = AuditChainCode::append_invalid_request;
  u64 ordinal = 0;
  AuditHash entry_hash{};
  bool boundary_crossed = false;   // this append sealed + linked a new page
  bool spare_was_prepared = false; // the boundary used a spare prepared off the path (false: the appender allocated inline)
  u32 writes = 0, syncs = 0;
  bool ok() const noexcept { return error == AuditChainCode::none; }
};
struct AuditPrepareResult {
  AuditChainCode error = AuditChainCode::none;
  bool prepared = false;  // a spare now exists (this call made it, or it already existed)
  u64 page = 0;
  bool ok() const noexcept { return error == AuditChainCode::none; }
};
// Non-blocking request for the management side to run PrepareSpare (never called under the chain mutex).
class AuditSpareRequestSink {
 public:
  virtual ~AuditSpareRequestSink() = default;
  virtual void PostSpareRequest() noexcept = 0;
};

// The chain mutex: FIFO within a class, and USER-path callers before MANAGEMENT callers. std::mutex is not fair: a thread that releases and re-acquires in a
// loop (an agent appending back to back) bars a waiting thread for seconds while each hold is milliseconds (measured in proof_r9_audit_concurrency: the longest
// wait for the chain mutex was 3.9 s while the longest hold was 44 ms). A plain FIFO ends the starvation but still queues a user append behind every management
// append ahead of it (user median 3x the quiet median with four agents). The owner's threading principle (management work must never make user work wait)
// asks for more: a waiting management append yields to any waiting user append, so a user waits for at most the ONE append in flight. Management callers set
// AuditAppendRequest::management; there is no management starvation concern (users append rarely; a management append waits only while a user append is waiting).
class AuditChainLock {
 public:
  void lock() { Acquire(false); }
  void unlock() {
    {
      std::lock_guard guard(mutex_);
      held_ = false;
    }
    condition_.notify_all();
  }
  void Acquire(bool management) {
    std::unique_lock guard(mutex_);
    const std::uint64_t ticket = management ? next_management_++ : next_user_++;
    if (!management) ++users_waiting_;
    condition_.wait(guard, [&] {
      return !held_ && (management ? (serving_management_ == ticket && users_waiting_ == 0) : serving_user_ == ticket);
    });
    held_ = true;
    if (management) ++serving_management_;
    else {
      ++serving_user_;
      --users_waiting_;
    }
  }

 private:
  std::mutex mutex_;
  std::condition_variable condition_;
  bool held_ = false;
  std::uint64_t next_user_ = 0, serving_user_ = 0, next_management_ = 0, serving_management_ = 0, users_waiting_ = 0;
};

class AuditChain {
 public:
  explicit AuditChain(const AuditChainBinding& binding) noexcept;
  AuditChain(const AuditChain&) = delete;
  AuditChain& operator=(const AuditChain&) = delete;

  // Streaming walk through the sink: derives the head, validates every page and entry (the codec, the hash links, the page roots, the
  // genesis against the anchor) and writes nothing. A damaged chain: `error` set, the chain marked damaged (every Append refuses
  // failed_closed) and the head NOT adopted. Call at open, on the thread that will use the sink; may be called again to rebuild.
  AuditWalkResult Load(scratchbird::storage::disk::CarefulWriteSink& sink) noexcept;
  AuditAppendResult Append(scratchbird::storage::disk::CarefulWriteSink& sink, const AuditAppendRequest& request) noexcept;
  // Management side: allocate (system-owned) and format the next page, unlinked, if none is prepared. Holds NO chain lock during I/O.
  AuditPrepareResult PrepareSpare(scratchbird::storage::disk::CarefulWriteSink& sink) noexcept;
  // Lock-free hints.
  bool SpareNeeded() const noexcept;  // the tail has <= 1 free slot and no spare is prepared
  bool has_spare() const noexcept { return spare_page_.load(std::memory_order_acquire) != 0; }
  void SetSpareRequestSink(AuditSpareRequestSink* sink) noexcept { sink_.store(sink, std::memory_order_release); }
  // The management port's write scope: whether [offset, offset+length) lies inside the chain's tail page or its prepared spare.
  bool OwnsExtent(u64 offset, u64 length) const noexcept;

  // Diagnostics (relaxed counters, never decisions): the longest time an append waited for the chain mutex, the longest time one append's durable
  // plan (write + sync) took while holding it, and the number of appends. They separate lock contention from device latency in the concurrency proof.
  struct Stats {
    std::uint64_t appends = 0, max_lock_wait_us = 0, max_hold_us = 0, max_plan_us = 0;
  };
  Stats stats() const noexcept {
    return {appends_.load(std::memory_order_relaxed), max_lock_wait_us_.load(std::memory_order_relaxed), max_hold_us_.load(std::memory_order_relaxed),
            max_plan_us_.load(std::memory_order_relaxed)};
  }
  AuditChainHead head() const;
  bool loaded() const noexcept { return loaded_.load(std::memory_order_acquire); }
  bool failed() const noexcept { return failed_.load(std::memory_order_acquire); }
  bool damaged() const noexcept { return damaged_.load(std::memory_order_acquire); }
  u32 page_size() const noexcept { return page_size_; }
  u32 slots_per_page() const noexcept { return slots_; }
  const AuditChainBinding& binding() const noexcept { return binding_; }

 private:
  struct Spare {
    u64 page = 0, sequence = 0;
    scratchbird::storage::disk::NativeCommonPageHeader header;
  };
  AuditChainCode AllocateSpare(scratchbird::storage::disk::CarefulWriteSink& sink, u64 sequence, Spare& out) noexcept;
  std::vector<byte> UnitZero(const Spare& spare, const AuditHash& root, const AuditHash& last) const;

  AuditChainBinding binding_;
  u32 page_size_ = 0, slots_ = 0;
  mutable AuditChainLock mutex_;    // the chain mutex (FIFO per class, users before management)
  mutable std::mutex spare_mutex_;  // guards spare_ only (tiny; lock order: mutex_ then spare_mutex_)
  AuditChainHead head_;
  AuditMerkleAccumulator accumulator_;  // the tail page's leaves
  u64 tail_sequence_ = 0;
  std::optional<Spare> spare_;
  std::atomic<bool> loaded_{false}, failed_{false}, damaged_{false}, preparing_{false};
  std::atomic<u64> tail_page_{0}, spare_page_{0}, tail_sequence_atomic_{0};
  // Pages being allocated or boundary-written right now (their image/seal/link writes are the chain's): a preparer (PrepareSpare) and an inline allocator
  // (a boundary append) can overlap, so there are several slots (lock-free: the scope is consulted from inside writes under other locks).
  static constexpr std::size_t kPendingSlots = 4;
  std::array<std::atomic<u64>, kPendingSlots> pending_{};
  std::size_t PendingAcquire(u64 page) noexcept;
  void PendingRelease(std::size_t slot) noexcept { if (slot < kPendingSlots) pending_[slot].store(0, std::memory_order_release); }
  void PendingSet(std::size_t slot, u64 page) noexcept { if (slot < kPendingSlots) pending_[slot].store(page, std::memory_order_release); }
  std::atomic<u32> tail_used_{0};
  std::atomic<AuditSpareRequestSink*> sink_{nullptr};
  std::atomic<std::uint64_t> appends_{0}, max_lock_wait_us_{0}, max_hold_us_{0}, max_plan_us_{0};
};

// The ManagementPort write scope of a management thread that appends to the chain: the chain's tail page and prepared spare page, and the
// allocation-map pages its system-owned page allocation updates. Both answers are lock-free (the scope is consulted from inside writes issued under
// the allocation mutex). Anything else stays refused by the port.
class AuditManagementWriteScope final : public scratchbird::storage::disk::ManagementWriteScope {
 public:
  AuditManagementWriteScope(const AuditChain& chain, const AllocationMapIndex& index) noexcept : chain_(chain), index_(index) {}
  bool PermitsWrite(std::uint64_t offset, std::uint64_t length) const noexcept override {
    if (chain_.OwnsExtent(offset, length)) return true;
    const std::uint32_t size = chain_.page_size();
    if (!size || length == 0) return false;
    const std::uint64_t first = offset / size;
    return first == (offset + length - 1) / size && index_.IsMapPage(first);
  }

 private:
  const AuditChain& chain_;
  const AllocationMapIndex& index_;
};

// ---------------------------------------------------------------- the walk and the verifier

// The walk, visiting every complete entry in order. Reads only. `pages`/`head` are filled up to the failure.
class AuditEntryVisitor {
 public:
  virtual ~AuditEntryVisitor() = default;
  virtual void Visit(const AuditEntry& entry, u64 page, u32 slot) noexcept = 0;
};
AuditWalkResult WalkAuditChain(scratchbird::storage::disk::CarefulWriteSink& sink, const AuditChainBinding& binding,
                               AuditEntryVisitor* visitor, AuditMerkleAccumulator* tail_accumulator = nullptr) noexcept;

enum class AuditVerifyLimit : std::uint8_t {
  total_rewrite_undetectable,        // a consistent rewrite of the whole chain, anchor and cross-references is not detectable locally
  tail_truncation_within_page,       // removing the last entries of the last page leaves a valid chain; only seals can reveal it
  no_signature,                      // no signature scheme exists (signature slots are zero)
};
constexpr std::string_view AuditVerifyLimitName(AuditVerifyLimit l) noexcept {
  switch (l) {
    case AuditVerifyLimit::total_rewrite_undetectable: return "total_rewrite_undetectable";
    case AuditVerifyLimit::tail_truncation_within_page: return "tail_truncation_within_page";
    case AuditVerifyLimit::no_signature: return "no_signature";
  }
  return "";
}
struct AuditVerifyOptions {
  const AuditTxnResolver* resolver = nullptr;
  // Allocated 0x0518 pages owned by the chain (from the allocation map): a page the walk never reached is `page_unreached` when it holds
  // entries (whole-page truncation) and the information `orphan_page` when it is empty (a crash left an unlinked spare).
  std::optional<std::vector<u64>> chain_owned_pages;
  bool require_seals = false;  // every committed transaction with entries must have a matching commit seal
  bool collect_entries = false;
};
struct AuditVerifyFinding {
  AuditChainCode code = AuditChainCode::none;
  u64 ordinal = 0, page = 0;
};
struct AuditEntryClass {
  u64 ordinal = 0;
  u16 kind = 0;
  Uuid transaction_uuid;
  AuditTxnClass txn_class = AuditTxnClass::none;
};
struct AuditVerifyReport {
  AuditChainCode first_error = AuditChainCode::none;  // none = clean (information findings do not count)
  std::vector<AuditVerifyFinding> findings;           // errors first-found order, then information
  AuditWalkResult walk;
  u64 class_count[5] = {0, 0, 0, 0, 0};               // by AuditTxnClass
  std::vector<AuditVerifyLimit> limits;               // what a clean verification still cannot prove
  std::vector<AuditEntryClass> entries;               // when collect_entries
  bool clean() const noexcept { return first_error == AuditChainCode::none; }
};
AuditVerifyReport VerifyAuditChain(scratchbird::storage::disk::CarefulWriteSink& sink, const AuditChainBinding& binding,
                                   const AuditVerifyOptions& options) noexcept;

// Commit seal payload (kind commit_seal): [0] entry count of the transaction, [1] first ordinal, [2] last ordinal, [3..6] the last
// entry's hash (4 x u64 little endian words). Helpers shared by the writer side and the verifier.
void PackAuditSealPayload(u64 count, u64 first_ordinal, u64 last_ordinal, const AuditHash& last_hash, std::array<u64, 16>& payload) noexcept;

}  // namespace scratchbird::storage::page
