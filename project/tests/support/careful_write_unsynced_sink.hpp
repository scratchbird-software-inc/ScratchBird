// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_CAREFUL_WRITE_PRECEDENCE (growth S1, tests.md section 2 "unsynced-subset sink").
// A sink that models LOST UNSYNCED WRITES: every WriteAt is buffered; Sync() flushes the buffered writes to the inner sink in issue order and
// then syncs it; ExtendTo is passed through at once (a reservation is metadata the proof does not lose) and counted as a durable event.
// Crash(subset) applies ONLY the chosen subset of the still-unsynced writes (in the order given, which may differ from issue order) to the
// inner sink, so a test can show the barrier discipline of a plan (a page is durable before any page that points to it): for every subset of
// the writes issued since the last Sync, the file the process would have after power loss is a valid state. Unlike the fork+_exit sinks it
// models a device that reorders and drops unsynced writes, but NOT one that lies about a completed flush.
//
// Reads see the buffered writes overlaid on the inner sink (the cache the process itself sees).
#include "careful_write.hpp"

#include <algorithm>
#include <cstring>
#include <span>
#include <vector>

namespace scratchbird::tests {

class UnsyncedSubsetSink final : public scratchbird::storage::disk::CarefulWriteSink {
 public:
  using BoundedIoResult = scratchbird::storage::disk::BoundedIoResult;
  using byte = scratchbird::core::platform::byte;
  using u32 = scratchbird::core::platform::u32;
  using u64 = scratchbird::core::platform::u64;
  struct Pending {
    u64 offset = 0;
    std::vector<byte> bytes;
  };
  explicit UnsyncedSubsetSink(scratchbird::storage::disk::CarefulWriteSink& inner) : inner_(inner) {}
  BoundedIoResult WriteAt(u64 offset, std::span<const byte> bytes) override {
    Pending p;
    p.offset = offset;
    p.bytes.assign(bytes.begin(), bytes.end());
    pending_.push_back(std::move(p));
    BoundedIoResult r;  // a buffered write succeeds in full
    r.bytes_transferred = bytes.size();
    r.requested_bytes = bytes.size();
    r.offset = offset;
    r.operation = scratchbird::storage::disk::BoundedIoOperation::write;
    r.native_attempted = true;
    return r;
  }
  BoundedIoResult ReadAt(u64 offset, std::span<byte> bytes) override {
    auto r = inner_.ReadAt(offset, bytes);
    if (!r.ok()) return r;
    for (const auto& p : pending_) {  // overlay the buffered writes (the process's own view)
      const u64 lo = std::max(offset, p.offset), hi = std::min<u64>(offset + bytes.size(), p.offset + p.bytes.size());
      if (lo < hi) std::memcpy(bytes.data() + (lo - offset), p.bytes.data() + (lo - p.offset), hi - lo);
    }
    return r;
  }
  BoundedIoResult Sync() override {
    for (const auto& p : pending_) {
      const auto w = inner_.WriteAt(p.offset, p.bytes);
      if (!w.ok()) return w;
    }
    pending_.clear();
    ++syncs_;
    return inner_.Sync();
  }
  bool forced_ordered() const noexcept override { return false; }
  scratchbird::storage::disk::CarefulExtendResult ExtendTo(
      u64 new_size_bytes, scratchbird::storage::disk::CarefulExtendReservation reservation) noexcept override {
    ++extends_;
    return inner_.ExtendTo(new_size_bytes, reservation);
  }
  // NEW (growth S4): size observation and tail discard pass through (a metadata event the proof does not lose).
  scratchbird::storage::disk::CarefulSizeResult ObserveSize() noexcept override { return inner_.ObserveSize(); }
  scratchbird::storage::disk::CarefulTruncateResult TruncateTo(u64 new_size_bytes) noexcept override { return inner_.TruncateTo(new_size_bytes); }
  // The writes issued since the last Sync.
  const std::vector<Pending>& pending() const noexcept { return pending_; }
  u32 syncs() const noexcept { return syncs_; }
  u32 extends() const noexcept { return extends_; }
  // Applies the pending writes at the given indexes, in that order, directly to the inner sink (no Sync), and drops the rest: the state
  // after a power loss that kept exactly this subset. The sink must not be used afterwards.
  void Crash(std::span<const std::size_t> subset) {
    for (const auto i : subset) (void)inner_.WriteAt(pending_[i].offset, pending_[i].bytes);
    pending_.clear();
  }

 private:
  scratchbird::storage::disk::CarefulWriteSink& inner_;
  std::vector<Pending> pending_;
  u32 syncs_ = 0, extends_ = 0;
};

}  // namespace scratchbird::tests
