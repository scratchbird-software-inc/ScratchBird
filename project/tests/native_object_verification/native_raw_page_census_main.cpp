// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
//
// SEARCH_KEY: SB_NATIVE_RAW_PAGE_CENSUS (native object verification E0). The independent raw page reader as its own process.
//   census <db> [--pages]          one CENSUS line, a TYPE line per page type, an OWNER line per (type, owner); --pages adds a PAGE line
//                                  per page. Exit 0 when the file has no structural fault, 1 otherwise (the fault is printed).
//   owned <db> <type> <owner-hex>  OWNED count=<pages of type <type> (hex 0x.. or decimal) whose allocation record names the owner>
//   only-file <dir> <file>         exit 0 when <dir> holds exactly the regular file <file> (the no-side-files check)
// The harness (native_object_verification_test) runs this binary in a child process; it never shares the engine's readers.

#include "native_raw_page_reader.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace rp = scratchbird::tests::raw_pages;

namespace {
std::uint32_t ParseType(const std::string& text) { return static_cast<std::uint32_t>(std::stoul(text, nullptr, 0)); }

int CensusMode(const std::string& path, bool pages) {
  const auto c = rp::ReadCensus(path);
  std::printf("CENSUS page_size=%u pages=%llu tail_bytes=%llu region_pages=%llu database=%s unformatted=%llu continuation=%llu errors=%llu "
              "map_pages=%llu mapped_slots=%llu record_mismatches=%llu ok=%d\n",
              c.page_size, static_cast<unsigned long long>(c.pages), static_cast<unsigned long long>(c.tail_bytes),
              static_cast<unsigned long long>(c.region_pages), rp::HexUuid(c.database_uuid).c_str(),
              static_cast<unsigned long long>(c.unformatted_pages), static_cast<unsigned long long>(c.continuation_pages),
              static_cast<unsigned long long>(c.error_pages), static_cast<unsigned long long>(c.map_pages),
              static_cast<unsigned long long>(c.mapped_slots), static_cast<unsigned long long>(c.record_mismatches), c.ok ? 1 : 0);
  for (const auto& [type, count] : c.type_counts) {
    std::string family;
    for (const auto& e : c.entries)
      if (e.page_class == rp::PageClass::header_page && e.type == type) { family = e.family; break; }
    std::printf("TYPE 0x%04x count=%llu family=%s\n", type, static_cast<unsigned long long>(count), family.c_str());
  }
  for (const auto& [key, count] : c.owner_counts)
    std::printf("OWNER type=0x%04x owner=%s count=%llu\n", key.first, rp::HexUuid(key.second).c_str(), static_cast<unsigned long long>(count));
  if (pages)
    for (const auto& e : c.entries)
      std::printf("PAGE %llu class=%s type=0x%04x family=%s state=%u owner=%s record_type=0x%04x%s%s\n", static_cast<unsigned long long>(e.number),
                  rp::PageClassName(e.page_class), e.type, e.family.c_str(), e.state, e.has_record ? rp::HexUuid(e.owner).c_str() : "-",
                  e.record_type, e.error.empty() ? "" : " error=", e.error.c_str());
  if (!c.ok) std::printf("CENSUS_FAULT %s\n", c.fault.c_str());
  else std::printf("CENSUS_OK\n");
  return c.ok ? 0 : 1;
}
}  // namespace

int main(int argc, char** argv) {
  if ((argc == 3 || argc == 4) && std::string(argv[1]) == "census")
    return CensusMode(argv[2], argc == 4 && std::string(argv[3]) == "--pages");
  if (argc == 5 && std::string(argv[1]) == "owned") {
    const auto owner = rp::ParseHexUuid(argv[4]);
    if (!owner) { std::printf("OWNED_FAULT owner_hex\n"); return 2; }
    const auto c = rp::ReadCensus(argv[2]);
    std::printf("OWNED count=%llu census_ok=%d\n", static_cast<unsigned long long>(rp::OwnedPages(c, ParseType(argv[3]), *owner)), c.ok ? 1 : 0);
    return c.ok ? 0 : 1;
  }
  if (argc == 4 && std::string(argv[1]) == "only-file") {
    std::string listing;
    const bool only = rp::OnlyFileInDirectory(argv[2], argv[3], &listing);
    std::printf("%s listing=%s\n", only ? "ONLY_FILE" : "SIDE_FILES", listing.c_str());
    return only ? 0 : 1;
  }
  std::fprintf(stderr, "usage: census <db> [--pages] | owned <db> <type> <owner-hex> | only-file <dir> <file>\n");
  return 2;
}
