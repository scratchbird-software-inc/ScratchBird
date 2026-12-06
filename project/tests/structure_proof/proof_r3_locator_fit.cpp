// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R3_LOCATOR_FIT (filespace catalog P1; tests.md C1 "fit/size bounds at 4096").
//
// Do the new catalog rows FIT a native catalog leaf page at page size S? The measuring instrument is the PRODUCTION leaf encoder (EncodeNativeCatalogLeaf over the
// row-data page layout), applied to the REAL filespace manifest row of a production-created database at S: its leaf page and row are read from the file, the row's
// metadata envelope (encoded with the production catalog metadata codec) is given the new payload, and the leaf is re-encoded. No arithmetic of this proof's own:
//   F.1 the created file's catalog leaf holds the filespace manifest row (found by decoding every leaf page with the production decoder).
//   F.2 the version 2 manifest row fits in its leaf at every size, in the first-filespace shape (488 payload bytes) and the largest shape (560): the page-size bound
//       of the new payload at the smallest page (4096 included).
//   F.3 the locator row: a row of locator_bytes of the MAXIMUM admitted length (kCatalogFilespaceLocatorMaximumBytes) fits ALONE in a leaf at S; the largest
//       length that fits at S is found by bisection and reported (it is the real capacity, a row never spans pages in this writer); the constant is at most the
//       smallest of the six sizes' capacities, so a locator the codec admits is a locator the leaf can hold.
//   Z.1 only the database file exists.
// Recorded limit: a leaf holding only this one row is the capacity of a row ALONE on a page; a leaf already holding other rows holds correspondingly less (the
// catalog writer starts a new leaf).
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"
#include "catalog_filespace_locator_codec.hpp"
#include "catalog_filespace_record_codec.hpp"
#include "catalog_record_codec.hpp"
#include "native_catalog_leaf_page.hpp"

#include <algorithm>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace c = scratchbird::core::catalog;
namespace d = scratchbird::storage::disk;
namespace db = scratchbird::storage::database;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

struct Found {
  bool ok = false;
  db::NativeCatalogLeafPage leaf;
  std::size_t row = 0;
  c::CatalogMetadataVersion metadata;
};

Found FindManifestLeaf(const std::filesystem::path& path, u32 S, u64 total) {
  Found f;
  for (u64 page = 1; page < total; ++page) {
    gr::Bytes bytes;
    if (!gr::PRead(path, page * S, bytes, S)) continue;
    if (gr::Le32(bytes.data() + 16) != 6) continue;  // native catalog leaf pages are page type 6
    std::vector<scratchbird::core::platform::byte> image(bytes.begin(), bytes.end());
    const auto leaf = db::DecodeNativeCatalogLeaf(image);
    if (!leaf.ok()) continue;
    for (std::size_t i = 0; i < leaf.page->body.rows.size(); ++i) {
      const auto& cells = leaf.page->body.rows[i].cells;
      if (cells.empty()) continue;
      const auto m = c::DecodeCatalogMetadataVersion(cells.front().value.payload);
      if (!m.ok() || m.record.record.header.kind != c::CatalogRecordKind::filespace ||
          m.record.object_subtype != c::CatalogObjectSubtype::filespace)
        continue;
      f.ok = true;
      f.leaf = *leaf.page;
      f.row = i;
      f.metadata = m.record;
      return f;
    }
  }
  return f;
}
// Re-encodes the leaf with ONLY the manifest row, its metadata given `subtype` and `payload`.
bool Fits(const Found& f, c::CatalogObjectSubtype subtype, const std::string& payload) {
  auto leaf = f.leaf;
  leaf.body.rows.assign(1, f.leaf.body.rows[f.row]);
  auto m = f.metadata;
  m.object_subtype = subtype;
  m.record.payload = payload;
  const auto encoded = c::EncodeCatalogMetadataVersion(m);
  if (!encoded.ok()) return false;
  leaf.body.rows[0].cells.front().value.payload = encoded.bytes;
  return db::EncodeNativeCatalogLeaf(leaf).ok();
}
std::string LocatorPayload(const Found& f, const c::CatalogFilespaceRecord& manifest, std::size_t n) {
  c::CatalogFilespaceLocator l;
  l.locator_uuid = f.metadata.record.header.object_uuid.value;
  l.filespace_uuid = manifest.filespace_uuid.value;
  l.locator_kind = 2;
  l.locator_bytes.assign(n, 'p');
  l.locator_generation = 1;
  l.creator_transaction_number = 1;
  const auto e = c::EncodeCatalogFilespaceLocator(l);
  return e.ok() ? std::string(e.bytes.begin(), e.bytes.end()) : std::string{};
}
}  // namespace

int main(int argc, char** argv) {
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r3_locator_fit page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r3_locator_fit");
  const u64 total = gr::SmallTotal(S);
  const auto created = fixture.Create(total);
  if (!created.ok) {
    std::printf("F.0 FAIL create refused: %s %s\nPROOF_RED page_size=%u\n", created.code.c_str(), created.detail.c_str(), S);
    return 1;
  }
  const auto found = FindManifestLeaf(fixture.database_path(), S, total);
  st::ProofFinding f1;
  f1.Require(found.ok, "F.1 the catalog leaf holding the filespace manifest row is found by the production decoder");
  rep.Report("F.1 the real manifest row", f1);
  if (!found.ok) return rep.Finish("r3_locator_fit", S, fixture);
  const auto manifest = c::DecodeCatalogFilespaceRecord(found.metadata.record.payload);
  {
    st::ProofFinding f;
    f.Require(manifest.ok() && manifest.record->schema_version == 2, "F.2 the created manifest row is payload version 2");
    f.Require(found.metadata.record.payload.size() == 488, "F.2 the first filespace's payload is 488 bytes (version 2, no optional field)");
    f.Require(Fits(found, c::CatalogObjectSubtype::filespace, found.metadata.record.payload), "F.2 the 488-byte version 2 row fits its leaf at this size (re-encoded, sanity of the instrument)");
    auto shadow = *manifest.record;
    shadow.filespace_role = 2;
    shadow.first_filespace = false;
    shadow.startup_authority = shadow.catalog_persistence_owner = shadow.filespace_manifest_owner = shadow.recovery_evidence_owner = false;
    shadow.shadow_of_uuid = shadow.filespace_uuid.value;
    shadow.locator_uuid = found.metadata.record.header.object_uuid.value;
    shadow.creation_request_uuid = found.metadata.record.header.row_uuid.value;
    shadow.filespace_uuid.value = found.metadata.record.header.row_uuid.value;
    const auto big = c::EncodeCatalogFilespaceRecord(shadow);
    f.Require(big.ok() && big.bytes.size() == 560, "F.2 the largest version 2 payload is 560 bytes");
    f.Require(big.ok() && Fits(found, c::CatalogObjectSubtype::filespace, std::string(big.bytes.begin(), big.bytes.end())), "F.2 the 560-byte version 2 row fits its leaf at this size");
    rep.Report("F.2 the version 2 manifest row fits at every size", f);
  }
  {
    st::ProofFinding f;
    const auto max_payload = LocatorPayload(found, *manifest.record, c::kCatalogFilespaceLocatorMaximumBytes);
    f.Require(!max_payload.empty(), "F.3 a locator of the maximum admitted length encodes");
    f.Require(!max_payload.empty() && Fits(found, c::CatalogObjectSubtype::filespace_locator, max_payload),
              "F.3 a locator row of " + std::to_string(c::kCatalogFilespaceLocatorMaximumBytes) + " bytes (the codec's maximum) fits ALONE in a leaf at this size");
    // the real capacity at this size, by bisection over the admitted lengths
    std::size_t lo = 1, hi = 4096;
    if (!Fits(found, c::CatalogObjectSubtype::filespace_locator, LocatorPayload(found, *manifest.record, 1))) hi = 0;
    while (lo < hi) {
      const std::size_t mid = (lo + hi + 1) / 2;
      if (Fits(found, c::CatalogObjectSubtype::filespace_locator, LocatorPayload(found, *manifest.record, mid))) lo = mid; else hi = mid - 1;
    }
    f.Note("capacity at " + std::to_string(S) + ": a locator row alone in a leaf holds " + std::to_string(hi ? lo : 0) + " locator bytes (the bisection is bounded above by the codec maximum " + std::to_string(c::kCatalogFilespaceLocatorMaximumBytes) +
           "; measured with that maximum temporarily 4096 the capacity was 3048 at 4096 and at least 4096 from 8192 up, 2027-01-31)");
    f.Require(hi != 0 && lo >= c::kCatalogFilespaceLocatorMaximumBytes, "F.3 the real capacity (" + std::to_string(lo) + ") is at least the codec's maximum");
    rep.Report("F.3 the locator row fits a leaf at this size", f);
  }
  return rep.Finish("r3_locator_fit", S, fixture);
}
