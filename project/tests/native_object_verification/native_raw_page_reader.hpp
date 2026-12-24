// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
//
// SEARCH_KEY: SB_NATIVE_RAW_PAGE_READER (native object verification E0, owner 2026-12-24).
// An INDEPENDENT raw page reader for native database files: test support, not engine code. It links nothing from the engine
// (no storage, disk or page library; only the C++ standard library), so its census is a genuine cross-check of what the
// engine's own readers report. It restates only the on-disk facts it must know, each as a constant below with the engine
// source that defines the same bytes (the format authority is the engine source; this file never includes it):
//   * the filespace bootstrap preamble "SBFP" at byte 0 (page size u32 at +8)        src/storage/disk/filespace_bootstrap.cpp
//   * the page-zero region: ceil(7040 / page size) pages, the common header at 4096 src/storage/disk/filespace_bootstrap.hpp
//   * the native common page header "SBPGV002" (128 bytes, FNV-1a checksum at +96)  src/storage/disk/native_common_page_header.cpp
//   * the in-place allocation map "SBAMIP01" (type 0x0003; 4-bit states at 512, 128-byte records naming each page's owner)
//                                                                                    src/storage/page/allocation_map_inplace_page.cpp
// Per page it reports the registered type code, the family magic (the 8 bytes after the common header), the allocation state
// and the OWNER UUID from the allocation record (the common header carries no owner; the allocation map does), and it
// cross-checks each record against the page's own header (type, page UUID, generation). Owner attribution matters: the
// catalog B-trees already use the index codes 0x0200/0x0202, so "an index page exists" proves nothing about a user index.
//
// It is also the "no side files" checker: OnlyFileInDirectory says whether a directory holds exactly the database file.

#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace scratchbird::tests::raw_pages {

using Uuid16 = std::array<std::uint8_t, 16>;

inline constexpr std::size_t kBootstrapBytes = 4096;          // SBFP preamble
inline constexpr std::size_t kPageZeroMinimumBytes = 7040;    // 4480 + 32 * 80
inline constexpr std::size_t kCommonHeaderBytes = 128;        // SBPGV002
inline constexpr std::size_t kFamilyOffset = 128;             // family header follows the common header
inline constexpr std::uint32_t kAllocationMapType = 0x0003;
inline constexpr std::size_t kAllocationStatesOffset = 512;
inline constexpr std::size_t kAllocationRecordBytes = 128;

enum class PageClass { header_page, page_zero_continuation, unformatted_zero, error };

struct PageEntry {
  std::uint64_t number = 0;
  PageClass page_class = PageClass::error;
  std::uint32_t type = 0;               // header type (header_page only)
  std::string family;                   // the 8 family-magic bytes, printable or hex
  std::uint64_t generation = 0;
  Uuid16 page_uuid{};
  bool mapped = false;                  // an allocation map slot covers this page
  std::uint8_t state = 0;               // allocation state nibble (0 free, 2 allocated, 7 preallocated, ...)
  bool has_record = false;
  Uuid16 owner{};                       // allocation record owner (nil when none)
  std::uint32_t record_type = 0;
  std::string error;                    // the first structural fault of this page ("" when none)
};

struct Census {
  bool ok = false;                      // the file was read and has no structural fault
  std::string fault;                    // first fault (file level or page level)
  std::uint32_t page_size = 0;
  std::uint64_t pages = 0;              // whole pages in the file
  std::uint64_t tail_bytes = 0;         // a ragged tail (legal)
  std::uint64_t region_pages = 0;       // the page-zero region
  Uuid16 database_uuid{};
  std::vector<PageEntry> entries;
  std::map<std::uint32_t, std::uint64_t> type_counts;                       // header pages per type
  std::map<std::pair<std::uint32_t, Uuid16>, std::uint64_t> owner_counts;   // (type, owner) -> pages
  std::uint64_t unformatted_pages = 0, continuation_pages = 0, error_pages = 0;
  std::uint64_t map_pages = 0, mapped_slots = 0, record_mismatches = 0;
};

// Reads the whole file and classifies every page. Never writes.
Census ReadCensus(const std::string& path);
// Pages of `type` whose allocation record names `owner`.
std::uint64_t OwnedPages(const Census& census, std::uint32_t type, const Uuid16& owner);
// True when `directory` holds exactly one entry, the regular file `file_name` (no side file, no subdirectory).
bool OnlyFileInDirectory(const std::string& directory, const std::string& file_name, std::string* listing);

std::string HexUuid(const Uuid16& id);
std::optional<Uuid16> ParseHexUuid(const std::string& text);
const char* PageClassName(PageClass page_class);

}  // namespace scratchbird::tests::raw_pages
