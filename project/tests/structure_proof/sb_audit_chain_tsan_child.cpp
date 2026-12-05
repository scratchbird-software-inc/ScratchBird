// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_AUDIT_CHAIN_TSAN_CHILD (audit P3 follow-up, owner 2026-12-05: "add the TSan child for the audit concurrency (A7) to public_sanitizer_static_analysis_gate").
//
// The audit chain's concurrency under ThreadSanitizer. This executable compiles the chain's OWN sources (audit_chain.cpp, audit_chain_page.cpp, audit_chain_hash.cpp) with
// -fsanitize=thread (tests/structure_proof/CMakeLists.txt) and links the rest of the engine's storage library uninstrumented: races in the chain's state (the chain mutex,
// the head/tail/spare atomics, the per-page accumulator, the pending-page slots) are what it can see; races inside uninstrumented libraries are NOT covered (stated limit).
// The proof_r9_audit_concurrency proof (A7) is the functional twin at every page size on a production-created database through the real ManagementPorts; this child has the
// same shape on an in-memory sink so that TSan can watch it: FOUR management-class writers (`management = true`), TWO user-class writers and ONE verifying reader
// run together on ONE chain at 131072-byte pages (255 slots: no page growth is needed, so no allocation index is bound). It must end with every append successful, the
// head at the exact count, the reader's every pass clean, and a final clean verification. The gate runs it under `setarch -R` (the machine's TSan/ASLR problem, owner
// 2026-12-04) and requires exit 0 with no TSan report (TSan reports end the process with a non-zero exit).
#include "audit_chain.hpp"
#include "native_common_page_header.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {
namespace pg = scratchbird::storage::page;
namespace dk = scratchbird::storage::disk;
using scratchbird::core::platform::Uuid;
using byte = scratchbird::core::platform::byte;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

constexpr u32 kPage = 131072;
constexpr u64 kFirstPage = 1;
constexpr unsigned kAgents = 4, kAgentRuns = 30, kUsers = 2, kUserAppends = 40;

Uuid V7(u64 tag) {
  Uuid id;
  for (std::size_t i = 0; i < 16; ++i) id.bytes[i] = static_cast<byte>(0x31 + 7 * i);
  for (std::size_t i = 0; i < 8; ++i) id.bytes[i] = static_cast<byte>(tag >> (8 * i));
  id.bytes[6] = static_cast<byte>(0x70 | (id.bytes[6] & 0x0f));
  id.bytes[8] = static_cast<byte>(0x80 | (id.bytes[8] & 0x3f));
  return id;
}

// An in-memory file: every call is atomic under one mutex (a pwrite/pread on a real descriptor is).
class MemorySink final : public dk::CarefulWriteSink {
 public:
  explicit MemorySink(std::size_t bytes) : data_(bytes, 0) {}
  dk::BoundedIoResult WriteAt(u64 offset, std::span<const byte> bytes) override {
    std::lock_guard lock(mutex_);
    dk::BoundedIoResult r;
    r.operation = dk::BoundedIoOperation::write;
    r.offset = offset;
    r.requested_bytes = bytes.size();
    if (offset + bytes.size() > data_.size()) {
      r.error = dk::BoundedIoError::native_failure;
      return r;
    }
    std::memcpy(data_.data() + offset, bytes.data(), bytes.size());
    r.bytes_transferred = bytes.size();
    return r;
  }
  dk::BoundedIoResult ReadAt(u64 offset, std::span<byte> bytes) override {
    std::lock_guard lock(mutex_);
    dk::BoundedIoResult r;
    r.operation = dk::BoundedIoOperation::read;
    r.offset = offset;
    r.requested_bytes = bytes.size();
    if (offset + bytes.size() > data_.size()) {
      r.error = dk::BoundedIoError::native_failure;
      return r;
    }
    std::memcpy(bytes.data(), data_.data() + offset, bytes.size());
    r.bytes_transferred = bytes.size();
    return r;
  }
  dk::BoundedIoResult Sync() override { return {}; }
  bool forced_ordered() const noexcept override { return true; }
  dk::CarefulExtendResult ExtendTo(u64, dk::CarefulExtendReservation) noexcept override { return {}; }
  dk::CarefulSizeResult ObserveSize() noexcept override { return {}; }
  dk::CarefulTruncateResult TruncateTo(u64) noexcept override { return {}; }

 private:
  std::mutex mutex_;
  std::vector<byte> data_;
};

std::atomic<u64> g_next_uuid{1000};
int g_failures = 0;
void Check(bool ok, const char* what) {
  if (ok) return;
  ++g_failures;
  std::printf("CHECK_FAIL %s\n", what);
}
}  // namespace

int main() {
  const auto* profile = dk::FindCanonicalFilespacePageProfileForSize(kPage);
  if (!profile) return 2;
  MemorySink sink(4 * static_cast<std::size_t>(kPage));
  dk::NativeCommonPageHeader header;
  header.page_size_bytes = kPage;
  header.page_type = pg::kAuditChainPageType;
  header.database_uuid = V7(1);
  header.filespace_uuid = V7(2);
  header.page_uuid = V7(3);
  header.page_number = kFirstPage;
  header.page_generation = 1;
  header.page_size_profile_uuid = profile->uuid;
  const Uuid chain_uuid = V7(9);
  pg::AuditPageFormat format;
  format.header = header;
  format.chain_uuid = chain_uuid;
  format.sequence = 0;
  std::vector<byte> image(kPage, 0);
  if (pg::FormatAuditChainPage(format, image) != pg::AuditChainCode::none) return 3;
  pg::AuditEntry genesis;
  genesis.kind = static_cast<std::uint16_t>(pg::AuditEntryKind::genesis);
  genesis.ordinal = 0;
  genesis.entry_uuid = V7(4);
  genesis.event_time_utc_us = 1'700'000'000'000'000ull;
  std::vector<byte> encoded(512);
  if (pg::EncodeAuditEntry(genesis, std::span<byte, 512>(encoded.data(), 512)) != pg::AuditChainCode::none) return 4;
  if (!pg::AppendAuditEntryBytes(image, 0, std::span<const byte, 512>(encoded.data(), 512)).ok()) return 5;
  if (!sink.WriteAt(kFirstPage * kPage, image).ok()) return 6;

  pg::AuditChainBinding binding;
  binding.database_uuid = header.database_uuid;
  binding.chain_uuid = chain_uuid;
  binding.filespace_uuid = header.filespace_uuid;
  binding.page_size_profile_uuid = profile->uuid;
  binding.first_page = kFirstPage;
  pg::AuditChain chain(binding);
  const auto loaded = chain.Load(sink);
  if (!loaded.ok()) {
    std::printf("CHECK_FAIL load %s\n", std::string(pg::AuditChainCodeString(loaded.error)).c_str());
    return 7;
  }

  std::atomic<bool> go{false}, stop_reader{false};
  std::atomic<u64> failures{0}, reader_passes{0}, reader_errors{0};
  const auto append = [&](bool management, unsigned run, u64 tag) {
    pg::AuditAppendRequest request;
    request.management = management;
    request.entry.kind = static_cast<std::uint16_t>(tag % 2 ? pg::AuditEntryKind::growth_requested : pg::AuditEntryKind::growth_completed);
    request.entry.entry_uuid = V7(g_next_uuid.fetch_add(1));
    request.entry.event_time_utc_us = 1'700'000'000'000'000ull + g_next_uuid.load();
    request.entry.transaction_uuid = V7(50000 + tag);
    request.entry.transaction_order = 7000 + run;
    request.entry.run_uuid = V7(60000 + tag / 2);
    request.entry.payload[0] = tag;
    if (!chain.Append(sink, request).ok()) ++failures;
  };
  std::thread reader([&] {
    while (!stop_reader.load()) {
      const auto report = pg::VerifyAuditChain(sink, binding, {});
      ++reader_passes;
      if (!report.clean()) ++reader_errors;
    }
  });
  std::vector<std::thread> threads;
  for (unsigned a = 0; a < kAgents; ++a)
    threads.emplace_back([&, a] {
      while (!go.load()) std::this_thread::yield();
      for (unsigned run = 0; run < kAgentRuns; ++run) append(true, run, a * 1000 + run);
    });
  for (unsigned u = 0; u < kUsers; ++u)
    threads.emplace_back([&, u] {
      while (!go.load()) std::this_thread::yield();
      for (unsigned i = 0; i < kUserAppends; ++i) append(false, i, 100000 + u * 1000 + i);
    });
  go.store(true);
  for (auto& t : threads) t.join();
  stop_reader.store(true);
  reader.join();

  const u64 expected = 1 + static_cast<u64>(kAgents) * kAgentRuns + static_cast<u64>(kUsers) * kUserAppends;
  Check(failures.load() == 0, "every append succeeded");
  Check(chain.head().entries == expected, "the head counts every entry");
  Check(reader_passes.load() > 0 && reader_errors.load() == 0, "the concurrent reader verified clean on every pass");
  const auto final_report = pg::VerifyAuditChain(sink, binding, {});
  Check(final_report.clean() && final_report.walk.head.entries == expected, "the final verification is clean with the exact count");
  std::printf("TSAN_CHILD entries=%llu reader_passes=%llu failures=%d\n", static_cast<unsigned long long>(chain.head().entries),
              static_cast<unsigned long long>(reader_passes.load()), g_failures);
  return g_failures == 0 ? 0 : 1;
}
