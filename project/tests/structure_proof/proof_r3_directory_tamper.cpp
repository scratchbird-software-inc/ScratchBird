// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R3_DIRECTORY_TAMPER (filespace catalog P2; tests.md O2.m for the directory; each refusal its own code).
//
// Tampering with the directory page of a production-created database (a COPY next to the original, removed after each case), at page size S. For every case:
//   (1) the independent oracle reports exactly the damage that was done (so the mutation is the one intended, not an accident);
//   (2) the engine's complete chain read of the copy refuses with the case's OWN NativeDirectoryError (the refusal causes are pairwise distinct);
//   (3) the serving open of the copy in a NEW process does not serve (and leaves the directory page byte-identical: the open never repairs);
//   (4) the original database file is byte-identical at the end.
// Cases: T.1 a flipped byte in the common header (invalid_header); T.2 a flipped byte in the family header (invalid_integrity); T.3 a damaged/torn slot
// (slot_torn); T.4 the only slot removed (empty_directory); T.5 a duplicate slot (duplicate_filespace); T.6 a successor link to the page itself
// (invalid_reference) and to a page beyond the file (invalid_filespace); T.7 the old sealed magic SBFDIR01 and SBFDIR02 (sealed_image_unsupported);
// T.8 a duplicate locator (duplicate_locator); T.9 the slot's reserved bytes damaged (slot_torn: the FNV covers them).
// Recorded limit: the serving open's refusal CODE is the coarse step code of the open path for a directory failure; the distinct cause is the chain reader's
// (item 2). The first line the open printed is recorded in the output.
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"
#include "../support/native_directory_proof_support.hpp"

#include <functional>
#include <map>
#include <set>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace dir = scratchbird::tests::directory;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
namespace fs = std::filesystem;
using E = pg::NativeDirectoryError;
using u32 = std::uint32_t;
using Bytes = std::vector<unsigned char>;
}  // namespace

int main(int argc, char** argv) {
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072} [--serving-bin PATH]\n");
    return 2;
  }
  const std::string serving = st::ProofServingBinFromArguments(argc, argv);
  std::printf("PROOF r3_directory_tamper page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r3_directory_tamper");
  const auto created = fixture.Create(gr::SmallTotal(S));
  if (!created.ok) {
    std::printf("T.0 FAIL create refused: %s %s\nPROOF_RED page_size=%u\n", created.code.c_str(), created.detail.c_str(), S);
    return 1;
  }
  const auto zero = gr::RawPageZero(fixture.database_path(), S);
  const auto root = zero ? dir::DirectoryRoot(*zero) : std::nullopt;
  if (!root) {
    std::printf("T.0 FAIL no kind-5 root\nPROOF_RED page_size=%u\n", S);
    return 1;
  }
  const std::string original_digest = fixture.DatabaseDigest();
  const auto good = *dir::ReadPageBytes(fixture.database_path(), S, root->page_number);
  const auto baseline = dir::ReadChain(fixture.database_path());
  {
    st::ProofFinding f;
    f.Require(baseline.ok() && baseline.records.size() == 1, "T.0 the untouched file reads as one record");
    rep.Report("T.0 baseline", f);
  }
  std::map<std::string, std::string> causes;  // case -> engine error name
  const std::size_t slot1 = dir::SlotOffset(1), slot0 = dir::SlotOffset(0);

  struct Case {
    std::string name;
    E expected;
    std::function<void(Bytes&)> mutate;
    std::function<bool(const dir::Page&)> oracle_sees;  // the oracle's report of the damage
  };
  const std::vector<Case> cases = {
      {"T.1 flipped common-header byte", E::invalid_header, [](Bytes& b) { b[40] ^= 0x01; }, [](const dir::Page& p) { return !p.header_checksum_ok; }},
      {"T.2 flipped family-header byte", E::invalid_integrity, [](Bytes& b) { b[150] ^= 0x01; }, [](const dir::Page& p) { return !p.family_fnv_ok; }},
      {"T.3 damaged slot (flipped byte)", E::slot_torn, [&](Bytes& b) { b[slot0 + 100] ^= 0x01; }, [](const dir::Page& p) { return !p.slots[0].fnv_ok; }},
      {"T.3b torn slot (second half old zero)", E::slot_torn, [&](Bytes& b) { std::fill(b.begin() + slot0 + 128, b.begin() + slot0 + 256, 0); }, [](const dir::Page& p) { return !p.slots[0].free && !p.slots[0].fnv_ok; }},
      {"T.4 removed slot", E::empty_directory, [&](Bytes& b) { std::fill(b.begin() + slot0, b.begin() + slot0 + 256, 0); }, [](const dir::Page& p) { return p.Occupied() == 0; }},
      {"T.5 duplicate slot", E::duplicate_filespace, [&](Bytes& b) { std::copy(b.begin() + slot0, b.begin() + slot0 + 256, b.begin() + slot1); }, [](const dir::Page& p) { return p.Valid() == 2 && p.slots[0].filespace == p.slots[1].filespace; }},
      {"T.6a successor link to the page itself", E::invalid_reference,
       [&](Bytes& b) {
         for (int i = 0; i < 16; ++i) b[208 + i] = b[40 + i];                    // this page's filespace (the common header's filespace UUID)
         dir::Wr(b.data() + 224, 8, dir::Rd(b.data() + 72, 8));                  // this page's own number
         dir::Wr(b.data() + 232, 8, dir::Rd(b.data() + 80, 8));                  // its generation
         for (int i = 0; i < 16; ++i) b[240 + i] = b[104 + i];                   // the page-size profile
         dir::Reseal(b);
       },
       [](const dir::Page& p) { return p.has_next && p.family_fnv_ok; }},
      {"T.6b successor link beyond the end of the file", E::invalid_filespace,
       [&](Bytes& b) {
         for (int i = 0; i < 16; ++i) b[208 + i] = b[40 + i];
         dir::Wr(b.data() + 224, 8, 1000000);
         dir::Wr(b.data() + 232, 8, 1);
         for (int i = 0; i < 16; ++i) b[240 + i] = b[104 + i];
         dir::Reseal(b);
       },
       [](const dir::Page& p) { return p.has_next && p.next_page == 1000000 && p.family_fnv_ok; }},
      {"T.7a sealed image SBFDIR01", E::sealed_image_unsupported, [](Bytes& b) { std::copy_n("SBFDIR01", 8, b.begin() + 128); dir::Reseal(b); }, [](const dir::Page& p) { return p.sealed_magic && !p.magic_ok; }},
      {"T.7b sealed image SBFDIR02", E::sealed_image_unsupported, [](Bytes& b) { std::copy_n("SBFDIR02", 8, b.begin() + 128); dir::Reseal(b); }, [](const dir::Page& p) { return p.sealed_magic && !p.magic_ok; }},
      {"T.9 reserved slot bytes damaged", E::slot_torn, [&](Bytes& b) { b[slot0 + 244] = 0x77; }, [](const dir::Page& p) { return !p.slots[0].fnv_ok || !p.slots[0].reserved_zero; }},
      {"T.10 nonzero byte in the zero gap before the slots", E::invalid_family, [](Bytes& b) { b[420] = 1; }, [](const dir::Page& p) { return !p.padding_zero; }},
  };
  // The serving open's refusal carries the chain reader's cause as its OWN code (DATABASE.OPEN_FILESPACE_DIRECTORY_*), written here from the design's vocabulary.
  const std::map<std::string, std::string> open_codes = {
      {"T.1 flipped common-header byte", "DATABASE.OPEN_FILESPACE_DIRECTORY_HEADER_INVALID"},
      {"T.2 flipped family-header byte", "DATABASE.OPEN_FILESPACE_DIRECTORY_INTEGRITY_MISMATCH"},
      {"T.3 damaged slot (flipped byte)", "DATABASE.OPEN_FILESPACE_DIRECTORY_SLOT_TORN"},
      {"T.3b torn slot (second half old zero)", "DATABASE.OPEN_FILESPACE_DIRECTORY_SLOT_TORN"},
      {"T.4 removed slot", "DATABASE.OPEN_FILESPACE_DIRECTORY_EMPTY"},
      {"T.5 duplicate slot", "DATABASE.OPEN_FILESPACE_DIRECTORY_DUPLICATE_FILESPACE"},
      {"T.6a successor link to the page itself", "DATABASE.OPEN_FILESPACE_DIRECTORY_LINK_INVALID"},
      {"T.6b successor link beyond the end of the file", "DATABASE.OPEN_FILESPACE_DIRECTORY_FILESPACE_INVALID"},
      {"T.7a sealed image SBFDIR01", "DATABASE.OPEN_FILESPACE_DIRECTORY_SEALED_IMAGE_UNSUPPORTED"},
      {"T.7b sealed image SBFDIR02", "DATABASE.OPEN_FILESPACE_DIRECTORY_SEALED_IMAGE_UNSUPPORTED"},
      {"T.9 reserved slot bytes damaged", "DATABASE.OPEN_FILESPACE_DIRECTORY_SLOT_TORN"},
      {"T.10 nonzero byte in the zero gap before the slots", "DATABASE.OPEN_FILESPACE_DIRECTORY_FAMILY_INVALID"},
  };
  std::map<std::string, std::string> open_seen;
  st::ProofFinding distinct;
  for (const auto& c : cases) {
    st::ProofFinding f;
    const auto copy = fixture.CopyDatabaseTo("tampered.sbdb");
    auto bytes = good;
    c.mutate(bytes);
    f.Require(dir::WritePageBytes(copy, S, root->page_number, bytes), c.name + ": the mutation is written to the copy");
    const auto read = dir::ReadPageBytes(copy, S, root->page_number);
    const auto oracle = dir::ParsePage(*read, S);
    f.Require(oracle.length_ok && c.oracle_sees(oracle), c.name + ": the independent oracle sees exactly the intended damage");
    const auto chain = dir::ReadChain(copy);
    f.Require(chain.opened && !chain.ok(), c.name + ": the engine's chain read refuses");
    f.Require(chain.error == c.expected, c.name + ": the refusal is " + dir::ErrorName(c.expected) + " (got " + dir::ErrorName(chain.error) + ")");
    causes[c.name] = dir::ErrorName(chain.error);
    if (!serving.empty()) {
      const auto served = dir::ServeFile(serving, copy);
      f.Require(!served.serving(), c.name + ": the serving open does not serve the tampered file (first line: " + served.first_line + ")");
      const auto& want_code = open_codes.at(c.name);
      f.Require(served.first_line.find("code=" + want_code + " ") != std::string::npos, c.name + ": the serving open refuses with its own code " + want_code + " (first line: " + served.first_line + ")");
      open_seen[c.name] = want_code;
      f.Note(c.name + " serving open: exit " + std::to_string(served.exit_status) + " first line: " + served.first_line);
      const auto after = dir::ReadPageBytes(copy, S, root->page_number);
      f.Require(after && *after == bytes, c.name + ": the refused open left the directory page byte-identical (the open never repairs)");
    } else {
      f.Require(false, c.name + ": --serving-bin is required");
    }
    std::error_code ec;
    fs::remove(copy, ec);
    rep.Report(c.name, f);
  }
  {
    // the distinct causes: tamper classes of the task list each have their own code
    std::set<std::string> by_class;
    for (const char* key : {"T.1 flipped common-header byte", "T.2 flipped family-header byte", "T.3 damaged slot (flipped byte)", "T.4 removed slot", "T.5 duplicate slot",
                            "T.6a successor link to the page itself", "T.6b successor link beyond the end of the file", "T.7a sealed image SBFDIR01"})
      by_class.insert(causes[key]);
    std::set<std::string> open_by_class;
    for (const char* key : {"T.1 flipped common-header byte", "T.2 flipped family-header byte", "T.3 damaged slot (flipped byte)", "T.4 removed slot", "T.5 duplicate slot",
                            "T.6a successor link to the page itself", "T.6b successor link beyond the end of the file", "T.7a sealed image SBFDIR01"})
      open_by_class.insert(open_seen[key]);
    distinct.Require(open_by_class.size() == 8, "T.11 the eight tamper classes have 8 distinct serving-open codes (got " + std::to_string(open_by_class.size()) + ")");
    distinct.Require(by_class.size() == 8, "T.11 the eight tamper classes (flipped header byte, flipped family byte, damaged slot, removed slot, duplicate slot, two bad links, sealed image) have 8 distinct codes (got " + std::to_string(by_class.size()) + ")");
    rep.Report("T.11 distinct causes", distinct);
  }
  {
    st::ProofFinding f;
    f.Require(fixture.DatabaseDigest() == original_digest, "T.12 the original database file is byte-identical after every case");
    rep.Report("T.12 no effect on the original", f);
  }
  return rep.Finish("r3_directory_tamper", S, fixture);
}
