// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
//
// SEARCH_KEY: SB_NATIVE_RAW_PAGE_READER. See the header: standard library only, never the engine's readers.

#include "native_raw_page_reader.hpp"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace scratchbird::tests::raw_pages {
namespace {

std::uint16_t L16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }
std::uint32_t L32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) | (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}
std::uint64_t L64(const std::uint8_t* p) {
  std::uint64_t v = 0;
  for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
  return v;
}
Uuid16 U(const std::uint8_t* p) {
  Uuid16 id{};
  std::memcpy(id.data(), p, 16);
  return id;
}
bool AllZero(const std::uint8_t* p, std::size_t n) { return std::all_of(p, p + n, [](std::uint8_t b) { return b == 0; }); }
bool IsNil(const Uuid16& id) { return AllZero(id.data(), id.size()); }

// The common header's checksum: FNV-1a 64 over the 128 bytes with bytes 96..103 (the stored checksum) taken as zero.
std::uint64_t HeaderChecksum(const std::uint8_t* h) {
  std::uint64_t value = 14695981039346656037ull;
  for (std::size_t i = 0; i < kCommonHeaderBytes; ++i) {
    value ^= (i >= 96 && i < 104) ? 0 : h[i];
    value *= 1099511628211ull;
  }
  return value;
}
std::string Family(const std::uint8_t* p) {
  bool printable = true;
  for (int i = 0; i < 8; ++i) printable = printable && p[i] >= 0x20 && p[i] < 0x7f;
  if (printable) return std::string(reinterpret_cast<const char*>(p), 8);
  static const char* digits = "0123456789abcdef";
  std::string out = "hex:";
  for (int i = 0; i < 8; ++i) { out.push_back(digits[p[i] >> 4]); out.push_back(digits[p[i] & 15]); }
  return out;
}
// Slots per in-place map page (allocation_map_inplace_page.cpp): the largest N with roundup128(512 + ceil(N/2)) + 128 N <= P.
std::uint64_t RecordsAt(std::uint64_t slots) { return (kAllocationStatesOffset + (slots + 1) / 2 + 127) / 128 * 128; }

}  // namespace

const char* PageClassName(PageClass page_class) {
  switch (page_class) {
    case PageClass::header_page: return "header";
    case PageClass::page_zero_continuation: return "page_zero_continuation";
    case PageClass::unformatted_zero: return "unformatted_zero";
    case PageClass::error: return "error";
  }
  return "error";
}

std::string HexUuid(const Uuid16& id) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (const auto b : id) { out.push_back(digits[b >> 4]); out.push_back(digits[b & 15]); }
  return out;
}
std::optional<Uuid16> ParseHexUuid(const std::string& text) {
  if (text.size() != 32) return std::nullopt;
  Uuid16 id{};
  for (std::size_t i = 0; i < 16; ++i) {
    int v = 0;
    for (int k = 0; k < 2; ++k) {
      const char c = text[2 * i + k];
      const int n = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
      if (n < 0) return std::nullopt;
      v = v * 16 + n;
    }
    id[i] = static_cast<std::uint8_t>(v);
  }
  return id;
}

Census ReadCensus(const std::string& path) {
  Census c;
  std::ifstream in(path, std::ios::binary);
  if (!in) { c.fault = "open_failed"; return c; }
  std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (data.size() < kBootstrapBytes || std::memcmp(data.data(), "SBFP", 4) != 0) { c.fault = "bootstrap_magic"; return c; }
  c.page_size = L32(data.data() + 8);
  if (c.page_size < 4096 || c.page_size > 131072 || (c.page_size & (c.page_size - 1)) != 0) { c.fault = "bootstrap_page_size"; return c; }
  c.database_uuid = U(data.data() + 16);
  const std::uint64_t P = c.page_size;
  c.pages = data.size() / P;
  c.tail_bytes = data.size() % P;
  c.region_pages = (kPageZeroMinimumBytes + P - 1) / P;
  c.entries.resize(c.pages);
  for (std::uint64_t n = 0; n < c.pages; ++n) {
    auto& e = c.entries[n];
    e.number = n;
    const std::uint8_t* page = data.data() + n * P;
    if (n > 0 && n < c.region_pages) { e.page_class = PageClass::page_zero_continuation; ++c.continuation_pages; continue; }
    const std::uint8_t* h = page + (n == 0 ? kBootstrapBytes : 0);
    if (n != 0 && AllZero(page, P)) { e.page_class = PageClass::unformatted_zero; ++c.unformatted_pages; continue; }
    e.page_class = PageClass::error;
    if (std::memcmp(h, "SBPGV002", 8) != 0) e.error = "header_magic";
    else if (L32(h + 8) != kCommonHeaderBytes) e.error = "header_bytes";
    else if (L32(h + 12) != c.page_size) e.error = "header_page_size";
    else if (L64(h + 96) != HeaderChecksum(h)) e.error = "header_checksum";
    else if (L64(h + 72) != n) e.error = "header_page_number";
    else if (U(h + 24) != c.database_uuid) e.error = "header_database_uuid";
    if (!e.error.empty()) { ++c.error_pages; if (c.fault.empty()) c.fault = "page " + std::to_string(n) + ": " + e.error; continue; }
    e.page_class = PageClass::header_page;
    e.type = L32(h + 16);
    e.page_uuid = U(h + 56);
    e.generation = L64(h + 80);
    e.family = Family(h + kFamilyOffset);
    ++c.type_counts[e.type];
  }
  // The allocation map: every header page of type 0x0003 is an in-place map page (family SBAMIP01).
  for (std::uint64_t n = 0; n < c.pages; ++n) {
    const auto& m = c.entries[n];
    if (m.page_class != PageClass::header_page || m.type != kAllocationMapType) continue;
    const std::uint8_t* page = data.data() + n * P;
    const std::uint8_t* f = page + kFamilyOffset;
    ++c.map_pages;
    if (std::memcmp(f, "SBAMIP01", 8) != 0 || L16(f + 10) != kAllocationRecordBytes) {
      if (c.fault.empty()) c.fault = "map page " + std::to_string(n) + ": family";
      continue;
    }
    const std::uint64_t slots = L32(f + 12), records_at = L32(f + 16), first = L64(f + 48);
    if (records_at != RecordsAt(slots) || records_at + kAllocationRecordBytes * slots > P) {
      if (c.fault.empty()) c.fault = "map page " + std::to_string(n) + ": geometry";
      continue;
    }
    for (std::uint64_t i = 0; i < slots; ++i) {
      const std::uint64_t target = first + i;
      if (target >= c.pages) continue;  // beyond the file's extent (version-2 full coverage)
      auto& e = c.entries[target];
      if (e.mapped) { if (c.fault.empty()) c.fault = "page " + std::to_string(target) + ": mapped twice"; continue; }
      e.mapped = true;
      ++c.mapped_slots;
      e.state = static_cast<std::uint8_t>((page[kAllocationStatesOffset + i / 2] >> (4 * (i % 2))) & 15);
      const std::uint8_t* r = page + records_at + kAllocationRecordBytes * i;
      if (AllZero(r, kAllocationRecordBytes)) continue;
      if (L64(r) != target) { if (c.fault.empty()) c.fault = "page " + std::to_string(target) + ": record page number"; continue; }
      e.has_record = true;
      e.owner = U(r + 40);
      e.record_type = L32(r + 96);
      if (e.state == 0) continue;  // a record over a free slot is a legal crash leftover; readers ignore it
      bool mismatch = false;
      if (e.page_class == PageClass::header_page) {
        mismatch = e.record_type != e.type || U(r + 24) != e.page_uuid || L64(r + 80) != e.generation;
      } else if (target == 0 || e.page_class == PageClass::page_zero_continuation) {
        mismatch = false;  // the page-zero region's records describe the region, not a common header at offset 0
      } else {
        mismatch = true;  // an allocated slot over an all-zero page
      }
      if (mismatch) {
        ++c.record_mismatches;
        if (e.error.empty()) e.error = "allocation_record_mismatch";
        if (c.fault.empty()) c.fault = "page " + std::to_string(target) + ": allocation record does not match the page";
      }
    }
  }
  for (const auto& e : c.entries)
    if (e.page_class == PageClass::header_page) ++c.owner_counts[{e.type, e.has_record && e.state != 0 ? e.owner : Uuid16{}}];
  c.ok = c.fault.empty();
  return c;
}

std::uint64_t OwnedPages(const Census& census, std::uint32_t type, const Uuid16& owner) {
  if (IsNil(owner)) return 0;
  const auto found = census.owner_counts.find({type, owner});
  return found == census.owner_counts.end() ? 0 : found->second;
}

bool OnlyFileInDirectory(const std::string& directory, const std::string& file_name, std::string* listing) {
  namespace fs = std::filesystem;
  std::error_code error;
  bool only = true;
  std::size_t count = 0;
  std::string out;
  for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
    ++count;
    const auto name = it->path().filename().string();
    const bool regular = it->is_regular_file(error);
    out += name + (regular ? "" : "/") + " ";
    if (name != file_name || !regular) only = false;
  }
  if (error) { out += "(listing_failed) "; only = false; }
  if (count != 1) only = false;
  if (listing) *listing = out;
  return only;
}

}  // namespace scratchbird::tests::raw_pages
