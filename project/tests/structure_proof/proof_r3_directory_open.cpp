// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R3_DIRECTORY_OPEN (filespace catalog P2; tests.md O1 for the one-member case; owner decisions 2026-12-06 Q1/Q2).
//
// The production CREATE at page size S writes the in-place directory SBFDIR03, and a database with ONLY filespace 0 opens as before:
//   D.1 the kind-5 root names a page whose bytes the INDEPENDENT oracle (tests/support/native_directory_oracle.hpp) reads as a valid SBFDIR03 page: header
//       checksum, family header (magic, version 3, width 256, slots per page = floor((S-512)/256), FNV), zero padding and tail, no next link.
//   D.2 slot 0 is the first filespace: its filespace UUID / page-zero UUID / profile / page size equal page zero's; role 1, state 1; locator and creation
//       request and shadow-of NIL (the first filespace has no locator row); mirror 0, local number 0, state generation 1, flags 0; every other slot free (zero).
//   D.3 the engine's chain reader returns exactly that one record (the code under test agrees with the oracle), total_records 1, one page.
//   D.4 production open discovery succeeds; the serving open in a NEW process serves; the directory page is byte-identical after the open (the open never
//       edits the directory; verification is read-only); the stamped role/state of the member are informational (see the open proofs of P3).
//   D.5 the page is NOT a sealed image: the old magic SBFDIR01/SBFDIR02 does not occur and there is no SHA-256 seal field in the page.
//   Z.1 only the database file exists.
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"
#include "../support/native_directory_proof_support.hpp"

#include <algorithm>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace dir = scratchbird::tests::directory;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
using u32 = std::uint32_t;
}  // namespace

int main(int argc, char** argv) {
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072} [--serving-bin PATH]\n");
    return 2;
  }
  const std::string serving = st::ProofServingBinFromArguments(argc, argv);
  std::printf("PROOF r3_directory_open page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r3_directory_open");
  const auto created = fixture.Create(gr::SmallTotal(S));
  if (!created.ok) {
    std::printf("D.0 FAIL create refused: %s %s\nPROOF_RED page_size=%u\n", created.code.c_str(), created.detail.c_str(), S);
    return 1;
  }
  const auto zero = gr::RawPageZero(fixture.database_path(), S);
  if (!zero) {
    std::printf("D.0 FAIL page zero unreadable\nPROOF_RED page_size=%u\n", S);
    return 1;
  }
  const auto root = dir::DirectoryRoot(*zero);
  if (!root) {
    std::printf("D.0 FAIL page zero names no kind-5 root\nPROOF_RED page_size=%u\n", S);
    return 1;
  }
  const auto bytes = dir::ReadPageBytes(fixture.database_path(), S, root->page_number);
  st::ProofFinding f1, f2, f3, f4, f5;
  f1.Require(bytes.has_value(), "D.1 the directory page is readable at the kind-5 root");
  dir::Page page;
  if (bytes) page = dir::ParsePage(*bytes, S);
  f1.Require(page.length_ok, "D.1 the page is exactly one page long");
  f1.Require(page.header_checksum_ok, "D.1 the common header checksum (FNV-1a64 of 128 bytes) is valid");
  f1.Require(page.page_type == 9, "D.1 the common header page type is 9 (filespace directory)");
  f1.Require(page.magic_ok && page.version_ok, "D.1 the family magic is SBFDIR03, version 3");
  f1.Require(page.geometry_ok, "D.1 slot width 256 and slots per page = floor((S-512)/256)");
  f1.Require(page.slots.size() == (S - 512) / 256, "D.1 the oracle's slot count is floor((S-512)/256) = " + std::to_string((S - 512) / 256));
  f1.Require(page.family_fnv_ok, "D.1 the family header FNV-1a64 over bytes 128..375 is valid");
  f1.Require(page.padding_zero, "D.1 bytes 384..511, the header's reserved bytes and the page tail are zero");
  f1.Require(!page.has_next, "D.1 the single directory page has no successor link");
  f1.Require(page.creator_operation == dir::Id16{} && page.creator_transaction != dir::Id16{} && page.creator_local == 1,
             "D.1 the creator is the create's committed transaction (local number 1), not an operation");
  f1.Require(dir::SameId(page.object, root->object_uuid), "D.1 the page's object is the root's object UUID");
  rep.Report("D.1 the independent oracle reads a valid SBFDIR03 page at the kind-5 root", f1);

  f2.Require(page.Occupied() == 1 && page.Valid() == 1, "D.2 exactly one slot is occupied and valid");
  if (page.Occupied() >= 1) {
    const auto& s = page.slots[0];
    f2.Require(!s.free && s.Valid(), "D.2 slot 0 is the occupied one");
    f2.Require(dir::SameId(s.filespace, zero->bootstrap.filespace_uuid), "D.2 slot 0 filespace UUID = page zero's");
    f2.Require(dir::SameId(s.page_zero, zero->page_uuid), "D.2 slot 0 page-zero UUID = page zero's");
    f2.Require(dir::SameId(s.profile, zero->bootstrap.page_size_profile_uuid) && s.page_size == S, "D.2 slot 0 profile and page size = the file's");
    f2.Require(s.role == 1 && s.state == 1, "D.2 slot 0 is role 1 (active primary), state 1 (online)");
    f2.Require(dir::IsZero(s.locator.data(), 16), "D.2 the first filespace has a NIL locator UUID in its slot (it has no locator row)");
    f2.Require(dir::IsZero(s.request.data(), 16) && dir::IsZero(s.shadow_of.data(), 16), "D.2 no creation request and no shadowed filespace");
    f2.Require(s.mirror_state == 0 && s.shadow_failure == 0 && s.physical_id == 0 && s.state_generation == 1 && s.flags == 0,
               "D.2 mirror 0, failure flags 0, local number 0, state generation 1, flags 0");
    f2.Require(s.total_pages >= 1 && s.total_pages <= zero->total_pages, "D.2 the capacity floor is at most page zero's total");
    f2.Require(s.page_zero_generation >= 1 && s.page_zero_generation <= zero->page_generation && s.root_set_generation <= zero->root_set_generation,
               "D.2 the recorded generations are at most page zero's");
    f2.Require(dir::IsZero(s.encryption.data(), 16), "D.2 the unencrypted file names no encryption profile");
  }
  f2.Require(std::all_of(page.slots.begin() + std::min<std::size_t>(1, page.slots.size()), page.slots.end(), [](const dir::Slot& s) { return s.free; }),
             "D.2 every other slot is free (256 zero bytes)");
  rep.Report("D.2 slot 0 is the first filespace; every other slot is free", f2);

  const auto chain = dir::ReadChain(fixture.database_path());
  f3.Require(chain.ok(), std::string("D.3 the engine's chain reader succeeds (error ") + dir::ErrorName(chain.error) + ")");
  f3.Require(chain.pages == 1 && chain.records.size() == 1 && chain.total_records_reported == 1, "D.3 one page, one record, total_records 1");
  if (chain.ok() && chain.records.size() == 1 && page.Occupied() >= 1) {
    const auto& r = chain.records[0];
    const auto& s = page.slots[0];
    f3.Require(dir::SameId(s.filespace, r.bootstrap.filespace_uuid) && dir::SameId(s.page_zero, r.page_zero_uuid) && s.total_pages == r.total_pages &&
               s.state_generation == r.state_generation && s.role == r.bootstrap.filespace_role && s.state == r.bootstrap.lifecycle_state &&
               r.locator_uuid.is_nil() && r.creation_request_uuid.is_nil() && r.shadow_of_uuid.is_nil() && r.physical_filespace_id == 0 && !r.operation,
               "D.3 the engine's record equals the oracle's slot");
  }
  rep.Report("D.3 the engine's chain reader agrees with the oracle", f3);

  const auto discovered = fixture.Open();
  f4.Require(discovered.ok, "D.4 production open discovery succeeds: " + discovered.code);
  if (!serving.empty()) {
    const auto before = dir::ReadPageBytes(fixture.database_path(), S, root->page_number);
    const auto served = fixture.ServeInNewProcess(serving);
    f4.Require(served.exit_status == 0 && served.first_line.rfind("SERVING", 0) == 0, "D.4 the serving open in a new process serves: " + served.first_line);
    const auto after = dir::ReadPageBytes(fixture.database_path(), S, root->page_number);
    f4.Require(before && after && *before == *after, "D.4 the directory page is byte-identical after the serving open (verification is read-only)");
  } else {
    f4.Note("no --serving-bin: the serving open was not run");
    f4.Require(false, "D.4 --serving-bin is required for the serving open");
  }
  rep.Report("D.4 a database with only filespace 0 opens and serves", f4);

  if (bytes) {
    const std::string whole(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    f5.Require(whole.find("SBFDIR01") == std::string::npos && whole.find("SBFDIR02") == std::string::npos, "D.5 no sealed-image magic occurs in the page");
    // OLD: a SHA-256 seal sat at byte 296. In this family bytes 256..375 are reserved zero and 376..383 is an FNV; no 32-byte digest field exists.
    f5.Require(dir::IsZero(bytes->data() + 256, 120), "D.5 bytes 256..375 (where the sealed image kept its digest and next-image digest) are zero");
  }
  rep.Report("D.5 the page is not a sealed image", f5);
  return rep.Finish("r3_directory_open", S, fixture);
}
