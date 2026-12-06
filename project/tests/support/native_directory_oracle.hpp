// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once
// SEARCH_KEY: SB_DIRECTORY_ORACLE (filespace catalog P2; tests.md 0.4 "independent oracle").
// An INDEPENDENT raw-byte reader of the in-place filespace directory (SBFDIR03), in the style of native_audit_oracle.hpp: it parses a directory page from
// the file's own bytes with its own offsets, its own FNV-1a64 and its own slot arithmetic. No engine codec is used. The layout it implements is the table of the
// owner-approved design (plan.md of 2027-01-31-filespace-p0-p2), written here from the table, not from the codec:
//   0..127 common header (checksum FNV-1a64 over the 128 bytes with the field at 96 zero); 128..383 family header (magic, version 3, width 256, slots per page,
//   object, generation, creator transaction XOR operation, next link 48 bytes at 208, zero to 376, FNV-1a64 of [128,376) at 376); 384..511 zero; slot k at
//   512 + 256 k, 248 bytes of fields, FNV-1a64 of them at +248; a free slot is 256 zero bytes; the page's tail after the last slot is zero.
// Recorded limit: the page ZERO roots (which page is the directory) come from the engine's page-zero reader, the one primitive every structure proof shares.
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

namespace scratchbird::tests::directory {

using Bytes = std::vector<unsigned char>;
using Id16 = std::array<unsigned char, 16>;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

inline u64 Fnv1a64(const unsigned char* p, std::size_t n) {
  u64 v = 14695981039346656037ull;
  for (std::size_t i = 0; i < n; ++i) {
    v ^= p[i];
    v *= 1099511628211ull;
  }
  return v;
}
inline u64 Rd(const unsigned char* p, unsigned n) {
  u64 v = 0;
  for (unsigned i = 0; i < n; ++i) v |= static_cast<u64>(p[i]) << (8 * i);
  return v;
}
inline void Wr(unsigned char* p, unsigned n, u64 v) {
  for (unsigned i = 0; i < n; ++i) p[i] = static_cast<unsigned char>(v >> (8 * i));
}
inline Id16 IdAt(const unsigned char* p) {
  Id16 id;
  for (int i = 0; i < 16; ++i) id[i] = p[i];
  return id;
}
inline bool IsZero(const unsigned char* p, std::size_t n) {
  for (std::size_t i = 0; i < n; ++i)
    if (p[i]) return false;
  return true;
}
inline std::size_t SlotsPerPage(u32 page_size) { return page_size > 512 ? (page_size - 512) / 256 : 0; }
inline std::size_t SlotOffset(std::size_t k) { return 512 + 256 * k; }

// One 256-byte slot as the oracle reads it.
struct Slot {
  std::size_t index = 0;
  bool free = false;       // 256 zero bytes
  bool fnv_ok = false;     // FNV-1a64 of [0,248) equals the stored value (false for a free slot)
  bool reserved_zero = false;  // bytes 240..247
  Id16 filespace{}, profile{}, checksum{}, encryption{}, locator{}, page_zero{}, request{}, shadow_of{};
  Id16 operation_filespace{};
  u64 page_zero_generation = 0, root_set_generation = 0, total_pages = 0, verification_epoch = 0, state_generation = 0, operation_page = 0, operation_generation = 0;
  unsigned role = 0, state = 0, mirror_state = 0, shadow_failure = 0;
  u32 flags = 0, page_size = 0, format_generation = 0, physical_id = 0;
  bool Valid() const { return !free && fnv_ok && reserved_zero; }
};

struct Page {
  bool length_ok = false;
  bool header_checksum_ok = false;
  bool magic_ok = false, sealed_magic = false, version_ok = false;
  bool family_fnv_ok = false;
  bool geometry_ok = false;    // width 256 and slots-per-page as computed
  bool padding_zero = false;   // 384..511, header reserved bytes and the page tail
  Id16 object{}, creator_transaction{}, creator_operation{};
  u64 generation = 0, creator_local = 0;
  bool has_next = false;
  Id16 next_filespace{};
  u64 next_page = 0, next_generation = 0;
  u32 page_type = 0;
  std::vector<Slot> slots;     // every slot of the page, free ones included
  std::size_t Occupied() const {
    std::size_t n = 0;
    for (const auto& s : slots) n += !s.free;
    return n;
  }
  std::size_t Valid() const {
    std::size_t n = 0;
    for (const auto& s : slots) n += s.Valid();
    return n;
  }
  bool StructureOk() const { return length_ok && header_checksum_ok && magic_ok && version_ok && family_fnv_ok && geometry_ok && padding_zero; }
};

inline Slot ParseSlot(const unsigned char* p, std::size_t index) {
  Slot s;
  s.index = index;
  s.free = IsZero(p, 256);
  if (s.free) return s;
  s.fnv_ok = Rd(p + 248, 8) == Fnv1a64(p, 248);
  s.reserved_zero = IsZero(p + 240, 8);
  s.filespace = IdAt(p);
  s.profile = IdAt(p + 16);
  s.checksum = IdAt(p + 32);
  s.encryption = IdAt(p + 48);
  s.locator = IdAt(p + 64);
  s.page_zero = IdAt(p + 80);
  s.page_zero_generation = Rd(p + 96, 8);
  s.root_set_generation = Rd(p + 104, 8);
  s.total_pages = Rd(p + 112, 8);
  s.verification_epoch = Rd(p + 120, 8);
  s.role = static_cast<unsigned>(Rd(p + 128, 2));
  s.state = static_cast<unsigned>(Rd(p + 130, 2));
  s.flags = static_cast<u32>(Rd(p + 132, 4));
  s.page_size = static_cast<u32>(Rd(p + 136, 4));
  s.format_generation = static_cast<u32>(Rd(p + 140, 4));
  s.operation_filespace = IdAt(p + 144);
  s.operation_page = Rd(p + 160, 8);
  s.operation_generation = Rd(p + 168, 8);
  s.request = IdAt(p + 192);
  s.shadow_of = IdAt(p + 208);
  s.mirror_state = static_cast<unsigned>(Rd(p + 224, 2));
  s.shadow_failure = static_cast<unsigned>(Rd(p + 226, 2));
  s.physical_id = static_cast<u32>(Rd(p + 228, 4));
  s.state_generation = Rd(p + 232, 8);
  return s;
}

inline Page ParsePage(const Bytes& b, u32 page_size) {
  Page page;
  page.length_ok = b.size() == page_size && page_size >= 4096;
  if (!page.length_ok) return page;
  const unsigned char* p = b.data();
  {
    unsigned char head[128];
    for (int i = 0; i < 128; ++i) head[i] = p[i];
    for (int i = 96; i < 104; ++i) head[i] = 0;
    page.header_checksum_ok = Rd(p + 96, 8) == Fnv1a64(head, 128);
    page.page_type = static_cast<u32>(Rd(p + 16, 4));
  }
  const std::string magic(reinterpret_cast<const char*>(p + 128), 8);
  page.magic_ok = magic == "SBFDIR03";
  page.sealed_magic = magic == "SBFDIR01" || magic == "SBFDIR02";
  page.version_ok = Rd(p + 136, 2) == 3;
  page.family_fnv_ok = Rd(p + 376, 8) == Fnv1a64(p + 128, 248);
  page.geometry_ok = Rd(p + 138, 2) == 256 && Rd(p + 140, 4) == SlotsPerPage(page_size);
  page.object = IdAt(p + 144);
  page.generation = Rd(p + 160, 8);
  page.creator_transaction = IdAt(p + 168);
  page.creator_local = Rd(p + 184, 8);
  page.creator_operation = IdAt(p + 192);
  page.has_next = !IsZero(p + 208, 48);
  if (page.has_next) {
    page.next_filespace = IdAt(p + 208);
    page.next_page = Rd(p + 224, 8);
    page.next_generation = Rd(p + 232, 8);
  }
  const std::size_t n = SlotsPerPage(page_size);
  page.padding_zero = IsZero(p + 256, 120) && IsZero(p + 384, 128) && IsZero(p + SlotOffset(n), page_size - SlotOffset(n));
  for (std::size_t k = 0; k < n; ++k) page.slots.push_back(ParseSlot(p + SlotOffset(k), k));
  return page;
}

inline std::optional<Bytes> ReadPageBytes(const std::filesystem::path& path, u32 page_size, u64 page_number) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::nullopt;
  in.seekg(static_cast<std::streamoff>(page_number * page_size));
  Bytes b(page_size);
  in.read(reinterpret_cast<char*>(b.data()), static_cast<std::streamsize>(b.size()));
  if (static_cast<u32>(in.gcount()) != page_size) return std::nullopt;
  return b;
}
inline bool WritePageBytes(const std::filesystem::path& path, u32 page_size, u64 page_number, const Bytes& b) {
  std::fstream out(path, std::ios::binary | std::ios::in | std::ios::out);
  if (!out) return false;
  out.seekp(static_cast<std::streamoff>(page_number * page_size));
  out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
  out.flush();
  return static_cast<bool>(out);
}

// Builds slot bytes from the table (independent of the codec).
struct SlotSpec {
  Id16 filespace{}, profile{}, checksum{}, encryption{}, locator{}, page_zero{}, request{}, shadow_of{};
  u64 page_zero_generation = 1, root_set_generation = 1, total_pages = 64, verification_epoch = 0, state_generation = 1;
  unsigned role = 1, state = 1, mirror_state = 0, shadow_failure = 0;
  u32 flags = 0, page_size = 0, format_generation = 1, physical_id = 0;
};
inline void BuildSlot(const SlotSpec& s, unsigned char* p) {
  for (int i = 0; i < 256; ++i) p[i] = 0;
  for (int i = 0; i < 16; ++i) {
    p[i] = s.filespace[i];
    p[16 + i] = s.profile[i];
    p[32 + i] = s.checksum[i];
    p[48 + i] = s.encryption[i];
    p[64 + i] = s.locator[i];
    p[80 + i] = s.page_zero[i];
    p[192 + i] = s.request[i];
    p[208 + i] = s.shadow_of[i];
  }
  Wr(p + 96, 8, s.page_zero_generation);
  Wr(p + 104, 8, s.root_set_generation);
  Wr(p + 112, 8, s.total_pages);
  Wr(p + 120, 8, s.verification_epoch);
  Wr(p + 128, 2, s.role);
  Wr(p + 130, 2, s.state);
  Wr(p + 132, 4, s.flags);
  Wr(p + 136, 4, s.page_size);
  Wr(p + 140, 4, s.format_generation);
  Wr(p + 224, 2, s.mirror_state);
  Wr(p + 226, 2, s.shadow_failure);
  Wr(p + 228, 4, s.physical_id);
  Wr(p + 232, 8, s.state_generation);
  Wr(p + 248, 8, Fnv1a64(p, 248));
}
// Recomputes the family-header FNV and every occupied slot's FNV of a page image (so a mutation reaches the structural check).
inline void Reseal(Bytes& b) {
  Wr(b.data() + 376, 8, Fnv1a64(b.data() + 128, 248));
  for (std::size_t at = 512; at + 256 <= b.size(); at += 256)
    if (!IsZero(b.data() + at, 256)) Wr(b.data() + at + 248, 8, Fnv1a64(b.data() + at, 248));
}
}  // namespace scratchbird::tests::directory
