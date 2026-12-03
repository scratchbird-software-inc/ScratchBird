// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once

// SEARCH_KEY: SB_NATIVE_GROWTH_TEST_SUPPORT (native file growth steps S1-S3; tests.md groups A, K1 and the S3 allocation-index tests).
//
// Test-side tools shared by the proof_r0_growth_* proofs. TWO things are deliberately independent of the engine code under test:
//   1. OracleChain: a SECOND implementation of the allocation-map layout (raw bytes, pread) used as the oracle. It decodes the in-place
//      family from the documented layout (allocation_map_inplace_page.hpp header comment) without calling the engine's decoder, bounded by
//      page zero's total_pages, and counts free slots itself.
//   2. OracleSlotsPerPage: the coverage C recomputed from the layout rule (largest N with roundup128(512 + ceil(N/2)) + 128 N <= P), NOT
//      read from the design table and NOT from AllocationMapInplaceSlotsPerPage.
// ManualGrowth performs the growth steps of design G2-G7 by hand for a proof of the S1-S3 primitives (extend, new map pages, link, page-zero
// commit, index publication). It is TEST code, not the production growth operation (that is step S4); it exists so S2 (appended maps) and
// S3 (PublishGrowth under concurrent allocation) have a real file to run against.

#include "allocation_map_index.hpp"
#include "allocation_map_inplace_page.hpp"
#include "allocation_map_writer.hpp"
#include "careful_write.hpp"
#include "disk_device.hpp"
#include "filespace_bootstrap.hpp"
#include "filespace_page_zero.hpp"
#include "native_proof_fixture.hpp"
#include "uuid.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace scratchbird::tests::growth {

namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
using Bytes = std::vector<unsigned char>;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// The totals the proofs create at, per size: NOT a multiple of C (so the last map has beyond-extent slots), above the measured create
// minimum (proof_r0_capacity: 4096 1367, 8192 656, 16384 313, 32768 164, 65536 92) and cheap to write.
inline u64 SmallTotal(u32 page_size) {
  switch (page_size) {
    case 4096: return 1500;
    case 8192: return 800;
    case 16384: return 400;
    case 32768: return 300;
    case 65536: return 150;
    default: return 100;
  }
}
// Totals with at least two maps at every size and beyond-extent slots (used where chain length matters).
inline u64 TwoMapTotal(u32 page_size) { return page_size == 65536 ? 600 : page_size == 131072 ? 1100 : SmallTotal(page_size); }
// An exact multiple of C where that is cheap (<= 8 MiB of pages), else 0 (the size's exact-multiple case is arithmetic only).
inline u64 ExactMultipleTotal(u32 page_size) {
  switch (page_size) {
    case 4096: return 54 * 27;
    case 8192: return 12 * 59;
    case 16384: return 3 * 123;
    case 32768: return 251;
    default: return 0;
  }
}

// The oracle's own coverage rule (independent of AllocationMapInplaceSlotsPerPage).
inline u64 OracleSlotsPerPage(u32 page_size) {
  const auto roundup = [](u64 n) { return (n + 127) / 128 * 128; };
  u64 best = 0;
  for (u64 n = 1; n < page_size; ++n) {
    if (roundup(512 + (n + 1) / 2) + 128 * n <= page_size) best = n;
    else break;
  }
  return best;
}

inline u64 Le64(const unsigned char* p) {
  u64 v = 0;
  for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
  return v;
}
inline u32 Le32(const unsigned char* p) { return static_cast<u32>(p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<u32>(p[3]) << 24)); }
inline unsigned Le16(const unsigned char* p) { return static_cast<unsigned>(p[0] | (p[1] << 8)); }

inline bool PRead(const std::filesystem::path& path, u64 offset, Bytes& out, std::size_t bytes) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  out.assign(bytes, 0);
  std::size_t done = 0;
  while (done < bytes) {
    const auto n = ::pread(fd, out.data() + done, bytes - done, static_cast<off_t>(offset + done));
    if (n <= 0) {
      ::close(fd);
      return false;
    }
    done += static_cast<std::size_t>(n);
  }
  ::close(fd);
  return true;
}
inline u64 FileLength(const std::filesystem::path& path) {
  struct stat st {};
  return ::stat(path.c_str(), &st) == 0 ? static_cast<u64>(st.st_size) : 0;
}

struct OracleMap {
  u64 page = 0, sequence = 0, first_page = 0, format_total = 0, next = 0, next_generation = 0;
  unsigned version = 0;
  u32 slots = 0;
  u64 free_live = 0, allocated_live = 0, other_live = 0;
  bool beyond_clean = true;  // every slot at or beyond page zero's total is free and recordless
  unsigned creator_kind = 0;  // 1 transaction, 2 operation
};
struct OracleChain {
  std::string error;  // empty = the oracle accepts the chain
  u64 total = 0, covered = 0, free_live = 0, allocated_live = 0, beyond_slots = 0;
  std::vector<OracleMap> maps;
  bool ok() const { return error.empty(); }
};

// Walks the chain of `path` from `root_page` bounded by `total` (page zero's total_pages) from raw bytes.
inline OracleChain OracleReadChain(const std::filesystem::path& path, u32 page_size, u64 root_page, u64 total) {
  OracleChain out;
  out.total = total;
  const u64 C = OracleSlotsPerPage(page_size);
  u64 page = root_page, covered = 0, previous = 0;
  std::vector<u64> seen;
  Bytes image;
  for (std::size_t i = 0;; ++i) {
    if (page >= total) {
      out.error = "map " + std::to_string(i) + " lies at or beyond page zero's total (page " + std::to_string(page) + ")";
      return out;
    }
    if (std::find(seen.begin(), seen.end(), page) != seen.end()) {
      out.error = "cycle at page " + std::to_string(page);
      return out;
    }
    seen.push_back(page);
    if (!PRead(path, page * page_size, image, page_size)) {
      out.error = "unreadable map page " + std::to_string(page);
      return out;
    }
    const unsigned char* f = image.data() + 128;
    if (std::memcmp(f, "SBAMIP01", 8) != 0) {
      out.error = "not an in-place map at page " + std::to_string(page);
      return out;
    }
    OracleMap m;
    m.page = page;
    m.version = Le16(f + 8);
    m.slots = Le32(f + 12);
    m.sequence = Le64(f + 40);
    m.first_page = Le64(f + 48);
    m.format_total = Le64(f + 56);
    m.next = Le64(image.data() + 256);
    m.next_generation = Le64(image.data() + 264);
    static const unsigned char zeros[16] = {};
    const bool tx = std::memcmp(f + 64, zeros, 16) != 0, op = std::memcmp(f + 88, zeros, 16) != 0;
    m.creator_kind = tx && !op ? 1 : op && !tx ? 2 : 0;
    if (m.version != 1 && m.version != 2) {
      out.error = "unknown family version " + std::to_string(m.version);
      return out;
    }
    if (m.sequence != i || m.first_page != covered) {
      out.error = "sequence/first_page break at map " + std::to_string(i);
      return out;
    }
    if (m.version == 2 && m.slots != C) {
      out.error = "a version-2 map without full coverage";
      return out;
    }
    if (m.slots == 0 || m.slots > C) {
      out.error = "slot count out of range";
      return out;
    }
    if (m.format_total > total || m.format_total < previous || m.format_total <= m.first_page) {
      out.error = "format total out of order at map " + std::to_string(i);
      return out;
    }
    previous = m.format_total;
    for (u32 s = 0; s < m.slots; ++s) {
      const unsigned state = (image[512 + s / 2] >> (4 * (s % 2))) & 15;
      const u64 number = m.first_page + s;
      if (number < total) {
        if (state == 0) ++m.free_live;
        else if (state == 2) ++m.allocated_live;
        else ++m.other_live;
      } else {
        ++out.beyond_slots;
        // the record area is at records_at + 128 * s
        const std::size_t records_at = Le32(f + 16);
        bool zero = state == 0;
        for (std::size_t b = 0; zero && b < 128; ++b) zero = image[records_at + 128 * s + b] == 0;
        if (!zero) m.beyond_clean = false;
      }
    }
    covered += m.slots;
    out.free_live += m.free_live;
    out.allocated_live += m.allocated_live;
    out.maps.push_back(m);
    if (!m.beyond_clean) {
      out.error = "a slot beyond the page-zero total is not free and recordless";
      return out;
    }
    if (covered >= total) {
      out.covered = covered;
      return out;  // the map with the last page; its link, if any, is ignored
    }
    if (!m.next) {
      out.error = "the chain stops short of the total";
      return out;
    }
    page = m.next;
  }
}

// A production-created fixture database opened for the test's own reads and writes.
struct OpenFile {
  d::FileDevice device;
  std::unique_ptr<d::FileDeviceCarefulWriteSink> sink;
  d::FilespacePageZero zero;
  d::FilespaceRootReference allocation_root;
  pg::AllocationMapBinding binding;
  bool ok = false;
  std::string error;
  // `path` is the file to open (the fixture's database or a copy).
  explicit OpenFile(const std::filesystem::path& path, bool read_write = true) {
    const auto open = device.Open(path.string(), read_write ? d::FileOpenMode::open_existing : d::FileOpenMode::open_existing_read_only,
                                  d::DatabaseFileOwnership::native_data_file);
    if (!open.ok()) {
      error = "open";
      return;
    }
    const auto z = d::ReadFilespacePageZeroFromOpenDevice(device, nullptr);
    if (!z.ok()) {
      error = "page zero";
      return;
    }
    zero = *z.record;
    for (const auto& r : zero.roots)
      if (r.kind == 3) allocation_root = r;
    if (allocation_root.kind != 3) {
      error = "no kind-3 root";
      return;
    }
    binding = pg::AllocationMapBinding{zero.bootstrap.database_uuid, allocation_root};
    sink = std::make_unique<d::FileDeviceCarefulWriteSink>(device);
    ok = true;
  }
  // Releases the file (its data-file flock) so the proof can open it again.
  void Close() {
    sink.reset();
    (void)device.Close();
    ok = false;
  }
  ~OpenFile() { Close(); }
  OpenFile(const OpenFile&) = delete;
  OpenFile& operator=(const OpenFile&) = delete;
  u32 page_size() const { return zero.bootstrap.page_size_bytes; }
  d::FilespaceBootstrapBinding bootstrap() const {
    return {zero.bootstrap.database_uuid, zero.bootstrap.filespace_uuid, zero.bootstrap.page_size_profile_uuid};
  }
};

// Makes a UUIDv7 for test page identities (monotone per call; engine rule: binary16, version 7, RFC variant).
class IdSource {
 public:
  scratchbird::core::platform::Uuid Next() {
    scratchbird::core::platform::Uuid id;
    ++counter_;
    const u64 ms = 1789357072000ULL + counter_;
    for (int i = 0; i < 6; ++i) id.bytes[i] = static_cast<std::uint8_t>(ms >> (8 * (5 - i)));
    id.bytes[6] = 0x70;
    id.bytes[7] = static_cast<std::uint8_t>(counter_ >> 8);
    id.bytes[8] = 0x80;
    id.bytes[9] = 0x6d;
    id.bytes[14] = static_cast<std::uint8_t>(counter_ >> 8);
    id.bytes[15] = static_cast<std::uint8_t>(counter_);
    return id;
  }

 private:
  u64 counter_ = 0;
};

// A page allocation request for the proofs (page type 0x200 = the catalog leaf type the allocator accepts is NOT assumed: page type 5
// is looked up by the caller through d::IsRegisteredNativePageType).
inline unsigned PickRegisteredPageType() {
  for (unsigned t = 1; t < 0x400; ++t)
    if (d::IsRegisteredNativePageType(t)) return t == 3 ? 4 : t;  // not the map type itself
  return 0;
}

// ----- the hand-written growth steps (test code for S1-S3; the production operation is S4) -------------------------------------------
struct ManualGrowthResult {
  bool ok = false;
  std::string error;
  u64 old_total = 0, new_total = 0, appended = 0;
  std::vector<pg::AppendedMap> maps;
};

// Grows an OpenFile by `pages` pages: extend (reservation), write m new v2 map pages at the first page of their ranges (each covering
// itself), sync, link from the last old map, sync, the page-zero body (the commit), sync. Does NOT publish to an index (the caller does).
// `commit_page_zero` false stops before the commit (an unpublished link): used by the orphan-link cases.
// With `index` the chain facts come from the index snapshot (thread-safe against concurrent allocators) and the growth is PUBLISHED to it after the
// commit; without, from a production chain load.
inline ManualGrowthResult ManualGrow(OpenFile& f, u64 pages, IdSource& ids, pg::AllocationMapIndex* index = nullptr, bool commit_page_zero = true) {
  ManualGrowthResult out;
  const u32 P = f.page_size();
  const u32 C = pg::AllocationMapInplaceSlotsPerPage(P);
  const u64 T0 = f.zero.total_pages, T1 = T0 + pages;
  // The chain as the production walker reads it: coverage end E0, the last map.
  u64 E0 = 0, last_page = 0, last_generation = 0, chain_maps = 0;
  if (index) {
    const auto snap = index->Snapshot();
    if (snap.empty()) {
      out.error = "index not built";
      return out;
    }
    E0 = snap.back().first_page + snap.back().slots;
    last_page = snap.back().page;
    last_generation = snap.back().generation;
    chain_maps = snap.size();
  } else {
    auto loaded = pg::AllocationMapChain::Load(*f.sink, f.binding);
    if (!loaded.ok()) {
      out.error = "load before growth";
      return out;
    }
    const std::size_t last = loaded.chain->map_pages() - 1;
    E0 = loaded.chain->map_first_page(last) + loaded.chain->map_slots(last);
    last_page = loaded.chain->map_page(last);
    last_generation = loaded.chain->map_generation(last);
    chain_maps = loaded.chain->map_pages();
  }
  const u64 m = T1 > E0 ? (T1 - E0 + C - 1) / C : 0;
  out.old_total = T0;
  out.new_total = T1;
  out.appended = m;
  const auto ext = f.sink->ExtendTo(T1 * P, d::CarefulExtendReservation::require_native);
  if (!ext.ok()) {
    out.error = std::string("extend: ") + d::CarefulExtendErrorName(ext.error);
    return out;
  }
  // The new map pages.
  const auto map_object = f.allocation_root.object_uuid;
  const auto creator_op = ids.Next();
  std::vector<Bytes> images;
  std::vector<u64> page_numbers, generations;
  for (u64 j = 0; j < m; ++j) {
    const u64 R = E0 + j * C;
    pg::AllocationMapInplaceFormat fmt;
    fmt.header = {P, 3, f.zero.bootstrap.database_uuid, f.zero.bootstrap.filespace_uuid, ids.Next(), R, 1, 0,
                  f.zero.bootstrap.page_size_profile_uuid};
    fmt.object_uuid = map_object;
    fmt.sequence = chain_maps + j;
    fmt.first_page = R;
    fmt.slots = C;
    fmt.total_pages = T1;
    fmt.creator_operation_uuid = creator_op;
    if (j + 1 < m) {
      fmt.next_page = R + C;
      fmt.next_generation = 1;
    }
    std::vector<pg::NativeAllocationState> states(C, pg::NativeAllocationState::free);
    states[0] = pg::NativeAllocationState::allocated;
    pg::NativeAllocationRecord record;
    record.page_number = R;
    record.allocation_uuid = ids.Next();
    record.page_uuid = fmt.header.page_uuid;
    record.owner_uuid = map_object;
    record.creator_operation_uuid = creator_op;
    record.page_generation = 1;
    record.page_type = 3;
    Bytes image(P);
    const auto encoded = pg::EncodeAllocationMapInplacePage(fmt, states, std::span<const pg::NativeAllocationRecord>(&record, 1), image);
    if (encoded != pg::NativeAllocationError::none) {
      out.error = "encode appended map " + std::to_string(j);
      return out;
    }
    images.push_back(std::move(image));
    page_numbers.push_back(R);
    generations.push_back(1);
    out.maps.push_back({R, 1, R, C, 1});
  }
  for (std::size_t j = 0; j < images.size(); ++j) {
    const auto w = f.sink->WriteAt(page_numbers[j] * P, images[j]);
    if (!w.ok()) {
      out.error = "write appended map";
      return out;
    }
  }
  if (!f.sink->Sync().ok()) {
    out.error = "sync maps";
    return out;
  }
  // The link from the last old map (one 512-byte unit; its preimage is the current unit).
  if (m) {
    Bytes image(P);
    if (!f.sink->ReadAt(last_page * P, image).ok()) {
      out.error = "read last map";
      return out;
    }
    const auto edit = pg::SetAllocationMapInplaceNext(image, E0, 1, T0);
    if (!edit.ok()) {
      out.error = std::string("link edit ") + std::to_string(static_cast<int>(edit.error));
      return out;
    }
    if (edit.changed) {
      bool wrote = false;
      {
        // The publication window: the one write into a published map page happens under the index's allocation mutex (addendum G5).
        std::unique_lock<std::mutex> window;
        if (index) window = index->LockAllocation();
        wrote = f.sink->WriteAt(last_page * P + edit.unit_offset, std::span<const unsigned char>(image).subspan(edit.unit_offset, 512)).ok();
      }
      if (!wrote || !f.sink->Sync().ok()) {
        out.error = "write link";
        return out;
      }
    }
  }
  (void)last_generation;
  if (commit_page_zero) {
    auto after = f.zero;
    after.total_pages = T1;
    after.page_generation += 1;
    after.root_set_generation += 1;
    const auto a = d::EncodeFilespacePageZero(f.zero), b = d::EncodeFilespacePageZero(after);
    if (!a.ok() || !b.ok()) {
      out.error = "encode page zero";
      return out;
    }
    const auto body = d::WriteFilespacePageZeroGrowthBodyFromOpenDevice(f.device, f.bootstrap(), *a.bytes, *b.bytes,
                                                                        4 * d::FilespacePageZeroRegionBytes(P));
    if (!body.ok()) {
      out.error = "page-zero body " + std::to_string(static_cast<int>(body.error));
      return out;
    }
    f.zero = after;
    if (index) {
      const auto published = index->PublishGrowth(T1, out.maps);
      if (published != pg::AllocationWriteError::none) {
        out.error = "publish";
        return out;
      }
    }
  }
  out.ok = true;
  return out;
}

}  // namespace scratchbird::tests::growth
