// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "allocation_map_index.hpp"
#include "uuid.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

namespace scratchbird::storage::page {

// SEARCH_KEY: SB_GROWTH_MAILBOX (native file growth step S4; owner decision 4, 2026-12-03). The S9 INTERFACE ONLY: the mailbox type with a priority lane
// and the adapter that turns the allocation index's GrowthRequestSink post into a mailbox post. No agent is built here: the management thread (an
// agent in S9, a test thread today) takes requests with TryTake/WaitTake and runs the growth operation (native_filespace_growth.hpp).
//
// Properties: bounded (fixed `kCapacity` slots, no allocation on a post), ONE outstanding request per filespace (a later post coalesces into it;
// a higher lane replaces a lower one, never the reverse), two lanes (urgent before normal; first posted first inside a lane), a post never waits
// for I/O or for the management thread (a bounded, microsecond mutex hold), a full mailbox refuses (counted) instead of blocking.
enum class GrowthLane : std::uint8_t { normal = 0, urgent = 1 };

struct GrowthMailRequest {
  scratchbird::core::platform::Uuid filespace_uuid;  // identifiers are binary UUIDs, never names
  GrowthLane lane = GrowthLane::normal;
  GrowthReason reason = GrowthReason::allocation_refused;
  std::uint64_t total_pages = 0, free_pages = 0, reserve_pages = 0;
  std::uint64_t requested_pages = 0;  // 0 = the policy increment (decided by the taker)
  std::uint64_t sequence = 0;         // posting order (assigned by the mailbox)
  std::uint32_t posts_coalesced = 0;  // later posts folded into this request
};

class GrowthMailbox {
 public:
  static constexpr std::size_t kCapacity = 64;
  enum class PostOutcome : std::uint8_t { queued, coalesced, upgraded_to_urgent, full };

  // Non-blocking (never waits for the management thread or for I/O).
  PostOutcome Post(const GrowthMailRequest& request) noexcept {
    PostOutcome outcome;
    {
      std::lock_guard lock(mutex_);
      Slot* free_slot = nullptr;
      for (auto& slot : slots_) {
        if (!slot.used) {
          if (!free_slot) free_slot = &slot;
          continue;
        }
        if (slot.request.filespace_uuid == request.filespace_uuid) {
          ++slot.request.posts_coalesced;
          slot.request.total_pages = request.total_pages;
          slot.request.free_pages = request.free_pages;
          slot.request.reserve_pages = request.reserve_pages;
          if (request.requested_pages > slot.request.requested_pages) slot.request.requested_pages = request.requested_pages;
          if (request.lane == GrowthLane::urgent && slot.request.lane == GrowthLane::normal) {
            slot.request.lane = GrowthLane::urgent;
            slot.request.reason = request.reason;
            ++upgraded_;
            outcome = PostOutcome::upgraded_to_urgent;
          } else {
            ++coalesced_;
            outcome = PostOutcome::coalesced;
          }
          goto done;
        }
      }
      if (!free_slot) {
        ++refused_full_;
        outcome = PostOutcome::full;
        goto done;
      }
      free_slot->used = true;
      free_slot->request = request;
      free_slot->request.sequence = ++sequence_;
      ++queued_;
      outcome = PostOutcome::queued;
    }
  done:
    if (outcome != PostOutcome::full) {
      cv_.notify_one();
      // NEW (growth S9): the consumer's wake-up (the L5 controller sleeps on its own condition variable; no polling). Called OUTSIDE the mailbox mutex,
      // must not block or throw; never called for a refused (full) post.
      wake_inflight_.fetch_add(1, std::memory_order_acq_rel);
      if (auto fn = wake_fn_.load(std::memory_order_acquire)) fn(wake_ctx_.load(std::memory_order_acquire));
      wake_inflight_.fetch_sub(1, std::memory_order_acq_rel);
    }
    return outcome;
  }
  using WakeFn = void (*)(void*) noexcept;
  void SetWakeCallback(WakeFn fn, void* context) noexcept {
    wake_ctx_.store(context, std::memory_order_release);
    wake_fn_.store(fn, std::memory_order_release);
  }
  // Removes the callback and waits until no post is inside it, so its owner may be freed at once (never call it from the callback).
  void ClearWakeCallback() noexcept {
    wake_fn_.store(nullptr, std::memory_order_release);
    while (wake_inflight_.load(std::memory_order_acquire) != 0) std::this_thread::yield();
    wake_ctx_.store(nullptr, std::memory_order_release);
  }

  // The management thread: urgent lane first, oldest first inside a lane.
  bool TryTake(GrowthMailRequest& out) noexcept {
    std::lock_guard lock(mutex_);
    return TakeLocked(out);
  }
  bool WaitTake(GrowthMailRequest& out, std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    if (!cv_.wait_for(lock, timeout, [&] { return AnyLocked(); })) return false;
    return TakeLocked(out);
  }
  // NEW (growth S9): the lane of the request TryTake would return next, without taking it (the L5 priority decisions and the tests).
  bool PeekLane(GrowthLane& lane) const noexcept {
    std::lock_guard lock(mutex_);
    const Slot* best = nullptr;
    for (const auto& slot : slots_) {
      if (!slot.used) continue;
      if (!best || slot.request.lane > best->request.lane ||
          (slot.request.lane == best->request.lane && slot.request.sequence < best->request.sequence))
        best = &slot;
    }
    if (!best) return false;
    lane = best->request.lane;
    return true;
  }
  std::size_t pending() const noexcept {
    std::lock_guard lock(mutex_);
    std::size_t n = 0;
    for (const auto& slot : slots_) n += slot.used;
    return n;
  }
  std::uint64_t queued() const noexcept { std::lock_guard lock(mutex_); return queued_; }
  std::uint64_t coalesced() const noexcept { std::lock_guard lock(mutex_); return coalesced_; }
  std::uint64_t upgraded() const noexcept { std::lock_guard lock(mutex_); return upgraded_; }
  std::uint64_t refused_full() const noexcept { std::lock_guard lock(mutex_); return refused_full_; }

 private:
  struct Slot {
    bool used = false;
    GrowthMailRequest request;
  };
  bool AnyLocked() const noexcept {
    for (const auto& slot : slots_)
      if (slot.used) return true;
    return false;
  }
  bool TakeLocked(GrowthMailRequest& out) noexcept {
    Slot* best = nullptr;
    for (auto& slot : slots_) {
      if (!slot.used) continue;
      if (!best || slot.request.lane > best->request.lane ||
          (slot.request.lane == best->request.lane && slot.request.sequence < best->request.sequence))
        best = &slot;
    }
    if (!best) return false;
    out = best->request;
    best->used = false;
    return true;
  }
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::array<Slot, kCapacity> slots_{};
  std::uint64_t sequence_ = 0, queued_ = 0, coalesced_ = 0, upgraded_ = 0, refused_full_ = 0;
  std::atomic<WakeFn> wake_fn_{nullptr};
  std::atomic<void*> wake_ctx_{nullptr};
  std::atomic<std::uint32_t> wake_inflight_{0};
};

// The GrowthRequestSink adapter (one per filespace): installs on the AllocationMapIndex (SetGrowthRequestSink) and posts to the mailbox. An urgent
// index post (allocation refused, reserve used) goes to the urgent lane; a non-urgent one to the normal lane.
class GrowthMailboxSink final : public GrowthRequestSink {
 public:
  GrowthMailboxSink(GrowthMailbox& mailbox, const scratchbird::core::platform::Uuid& filespace_uuid) noexcept
      : mailbox_(mailbox), filespace_(filespace_uuid) {}
  void PostGrowthRequest(const GrowthRequest& r) noexcept override {
    GrowthMailRequest m;
    m.filespace_uuid = filespace_;
    m.lane = r.urgent ? GrowthLane::urgent : GrowthLane::normal;
    m.reason = r.reason;
    m.total_pages = r.total_pages;
    m.free_pages = r.free_pages;
    m.reserve_pages = r.reserve_pages;
    mailbox_.Post(m);
  }

 private:
  GrowthMailbox& mailbox_;
  scratchbird::core::platform::Uuid filespace_;
};

}  // namespace scratchbird::storage::page
