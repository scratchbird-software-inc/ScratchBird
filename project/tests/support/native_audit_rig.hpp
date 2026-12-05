// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_NATIVE_AUDIT_RIG (durable writers P2). A production-created fixture database opened by the test as the owner device, with the
// audit chain bound the way the hosted open binds it (first page, chain uuid, genesis hash from the file), the allocation index and the issuer.
// The chain's binding facts are read from raw bytes with the oracle (in this process: setup only; durable assertions use the new-process oracle).
#include "audit_chain.hpp"
#include "native_audit_oracle.hpp"
#include "native_growth_test_support.hpp"

#include <chrono>
#include <memory>

namespace scratchbird::tests::audit {
namespace gr = scratchbird::tests::growth;
namespace pg = scratchbird::storage::page;
namespace d = scratchbird::storage::disk;
namespace u = scratchbird::core::uuid;
using scratchbird::core::platform::Uuid;

inline Uuid UuidFromHex(const std::string& hex) {
  Uuid id;
  for (std::size_t i = 0; i < 16 && 2 * i + 1 < hex.size(); ++i) id.bytes[i] = static_cast<unsigned char>(std::stoi(hex.substr(2 * i, 2), nullptr, 16));
  return id;
}
inline pg::AuditHash HashFromHex(const std::string& hex) {
  pg::AuditHash h{};
  for (std::size_t i = 0; i < 32 && 2 * i + 1 < hex.size(); ++i) h[i] = static_cast<unsigned char>(std::stoi(hex.substr(2 * i, 2), nullptr, 16));
  return h;
}
inline Uuid TestUuid(unsigned tag) {
  Uuid id;
  for (std::size_t i = 0; i < 16; ++i) id.bytes[i] = static_cast<unsigned char>(0x30 + i * 7);
  for (std::size_t i = 0; i < 4; ++i) id.bytes[i] = static_cast<unsigned char>(tag >> (8 * i));  // the tag is in bytes 0..3: distinct per tag
  id.bytes[6] = 0x70 | (id.bytes[6] & 0x0f);
  id.bytes[8] = 0x80 | (id.bytes[8] & 0x3f);
  return id;
}
inline std::uint64_t NowMicros() {
  static std::atomic<std::uint64_t> last{1'700'000'000'000'000ull};
  return last.fetch_add(1);
}

struct AuditRig {
  gr::OpenFile file;
  pg::AllocationMapIndex index;
  std::unique_ptr<u::StandaloneUuidV7Issuer> issuer;
  std::unique_ptr<pg::AuditChain> chain;
  pg::AuditChainBinding binding;
  std::string error;
  bool ok = false;
  // `reserve`: the allocation index's reserve (user-owned allocations refuse at free <= reserve); 8 is the audit reserve floor.
  explicit AuditRig(const std::filesystem::path& path, bool read_write = true, std::uint64_t reserve = 8, bool load = true) : file(path, read_write) {
    if (!file.ok) {
      error = "open: " + file.error;
      return;
    }
    const auto raw = ReadChain(path, file.page_size());
    if (raw.first_page == 0) {
      error = "no chain first page: " + raw.error;
      return;
    }
    issuer = std::make_unique<u::StandaloneUuidV7Issuer>(u::StandaloneUuidV7Binding{file.zero.bootstrap.database_uuid, TestUuid(200)},
                                                          u::StandaloneUuidV7Policy{{}, 0, 1000});
    binding.database_uuid = file.zero.bootstrap.database_uuid;
    binding.filespace_uuid = file.zero.bootstrap.filespace_uuid;
    binding.page_size_profile_uuid = file.zero.bootstrap.page_size_profile_uuid;
    binding.chain_uuid = UuidFromHex(raw.chain_hex);
    binding.first_page = raw.first_page;
    binding.read_only_database = !read_write;
    binding.allocation_root = file.allocation_root;
    binding.issuer = issuer.get();
    binding.allocation_index = &index;
    if (!raw.pages.empty() && !raw.pages[0].entries.empty()) binding.anchor_genesis_hash = HashFromHex(raw.pages[0].entries[0].hash_hex);
    index.SetReservePages(reserve);
    chain = std::make_unique<pg::AuditChain>(binding);
    if (load) {
      const auto walked = chain->Load(*file.sink);
      if (!walked.ok()) {
        error = std::string("load: ") + std::string(pg::AuditChainCodeString(walked.error));
        return;
      }
    }
    ok = true;
  }
  void Close() {
    chain.reset();
    file.Close();
  }
  pg::AuditAppendRequest Request(unsigned kind, const Uuid& txn, std::uint64_t order, unsigned tag = 0) const {
    pg::AuditAppendRequest r;
    r.entry.kind = static_cast<std::uint16_t>(kind);
    r.entry.event_time_utc_us = NowMicros();
    r.entry.transaction_uuid = txn;
    r.entry.transaction_order = order;
    r.entry.run_uuid = TestUuid(tag);
    r.entry.payload[0] = tag;
    return r;
  }
};
}  // namespace scratchbird::tests::audit
