// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R10_RESOURCE_TAMPER (collation in the database, owner 2026-12-15 Q1).
//
// The PRODUCTION serving open (a new process per case) of damaged COPIES of a production-created file at one page size S. Every case
// must be REFUSED with SB_RESOURCE_SEED_INVALID and its own detail, and the refused open must leave the file byte-identical:
//   T.0 the clean file serves
//   T.1 page_seal_invalid       one byte of a content page flipped, the page NOT re-sealed
//   T.2 page_hash_mismatch      one byte of a content page flipped and the page RE-SEALED (its own seal is valid; the digest its
//                               predecessor or the artifact row holds no longer matches)
//   T.3 chain_invalid           a multi-page artifact's head page re-encoded (engine encoder) with a TERMINAL continuation and the row's
//                               head_sha256 re-bound to it (catalog leaf re-encoded): every digest holds, the chain is short
//   T.4 body_sha256_mismatch    one byte of an artifact row's body_sha256 (catalog leaf re-encoded)
//   T.5 content_sha256_mismatch one byte of an artifact row's content_sha256
//   T.6 artifact_missing        the bundle row lists a UUID that has no artifact row in place of its first artifact
//   T.7 cohort_sha256_mismatch  one byte of the bundle row's cohort_sha256
// The catalog edits use the engine's own encoders (leaf decode -> metadata decode -> payload edit -> re-encode), so only the edited field
// differs; the page edits use the engine's content-page codec or a raw byte flip.
#include "growth_proof_main.hpp"
#include "catalog_record_codec.hpp"
#include "catalog_resource_artifacts.hpp"
#include "native_catalog_leaf_page.hpp"
#include "native_resource_content_page.hpp"
#include "uuid.hpp"

#include <openssl/evp.h>

#include <fcntl.h>
#include <unistd.h>

#include <fstream>
#include <functional>
#include <iterator>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
namespace db = scratchbird::storage::database;
namespace cat = scratchbird::core::catalog;
namespace p = scratchbird::core::platform;
using Image = std::vector<p::byte>;

Image ReadAll(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return Image(std::istreambuf_iterator<char>(in), {});
}
void WriteAll(const std::filesystem::path& path, const Image& image) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
}
std::uint64_t Le(const p::byte* b, unsigned w) {
  std::uint64_t v = 0;
  for (unsigned i = 0; i < w; ++i) v |= std::uint64_t{b[i]} << (8 * i);
  return v;
}
void Reseal(Image& image, std::uint32_t S, std::uint64_t n) {
  p::byte* page = image.data() + n * S;
  std::fill(page + S - 32, page + S, p::byte{0});
  unsigned char digest[32];
  unsigned int len = 0;
  EVP_Digest(page, S, digest, &len, EVP_sha256(), nullptr);
  std::copy(digest, digest + 32, page + S - 32);
}
// Where the resource rows live: (page, decoded payload) for every artifact row and the bundle row.
struct Rows {
  std::vector<std::pair<std::uint64_t, cat::CatalogResourceArtifact>> artifacts;
  std::optional<std::pair<std::uint64_t, cat::CatalogResourceBundleSelection>> bundle;
};
Rows FindRows(const Image& image, std::uint32_t S) {
  Rows rows;
  for (std::uint64_t n = 0; n < image.size() / S; ++n) {
    const p::byte* page = image.data() + n * S;
    if (Le(page + 16, 4) != 6) continue;
    const auto leaf = db::DecodeNativeCatalogLeaf(std::vector<p::byte>(page, page + S));
    if (!leaf.ok()) continue;
    for (const auto& record : leaf.page->body.rows)
      for (const auto& cell : record.cells) {
        const auto m = cat::DecodeCatalogMetadataVersion(cell.value.payload);
        if (!m.ok()) continue;
        const auto& payload = m.record.record.payload;
        if (cat::IsCatalogResourceArtifactPayload(payload)) {
          const auto r = cat::DecodeCatalogResourceArtifact(payload);
          if (r.ok()) rows.artifacts.emplace_back(n, *r.record);
        } else if (cat::IsCatalogResourceBundleSelectionPayload(payload)) {
          const auto r = cat::DecodeCatalogResourceBundleSelection(payload);
          if (r.ok()) rows.bundle.emplace(n, *r.record);
        }
      }
  }
  return rows;
}
// One row's payload replaced, with the engine's encoders; `match` picks the one cell by its decoded payload.
bool EditRow(Image& image, std::uint32_t S, std::uint64_t n, const std::function<bool(const std::string&)>& match,
             const std::function<void(std::string&)>& edit) {
  std::vector<p::byte> page(image.begin() + n * S, image.begin() + (n + 1) * S);
  auto leaf = db::DecodeNativeCatalogLeaf(page);
  if (!leaf.ok()) return false;
  auto body = leaf.page->body;
  unsigned edited = 0;
  for (auto& record : body.rows)
    for (auto& cell : record.cells) {
      auto decoded = cat::DecodeCatalogMetadataVersion(cell.value.payload);
      if (!decoded.ok() || !match(decoded.record.record.payload)) continue;
      edit(decoded.record.record.payload);
      const auto reencoded = cat::EncodeCatalogMetadataVersion(decoded.record);
      if (!reencoded.ok()) return false;
      cell.value.payload = reencoded.bytes;
      ++edited;
    }
  if (edited != 1) return false;
  db::NativeCatalogLeafPage out{leaf.page->header, std::move(body)};
  const auto encoded = db::EncodeNativeCatalogLeaf(out);
  if (!encoded.ok() || encoded.bytes.size() != S) return false;
  std::copy(encoded.bytes.begin(), encoded.bytes.end(), image.begin() + n * S);
  return true;
}
bool EditArtifact(Image& image, std::uint32_t S, std::uint64_t n, const p::Uuid& id,
                  const std::function<void(cat::CatalogResourceArtifact&)>& edit) {
  return EditRow(image, S, n,
                 [&](const std::string& payload) {
                   if (!cat::IsCatalogResourceArtifactPayload(payload)) return false;
                   const auto r = cat::DecodeCatalogResourceArtifact(payload);
                   return r.ok() && r.record->artifact_uuid == id;
                 },
                 [&](std::string& payload) {
                   auto r = *cat::DecodeCatalogResourceArtifact(payload).record;
                   edit(r);
                   std::array<p::byte, cat::kCatalogResourceArtifactPayloadBytes> bytes;
                   const auto encoded = cat::EncodeCatalogResourceArtifactInto(r, bytes);
                   payload.assign(reinterpret_cast<const char*>(encoded.bytes.data()), encoded.bytes.size());
                 });
}
bool EditBundle(Image& image, std::uint32_t S, std::uint64_t n, const std::function<void(cat::CatalogResourceBundleSelection&)>& edit) {
  return EditRow(image, S, n, [](const std::string& payload) { return cat::IsCatalogResourceBundleSelectionPayload(payload); },
                 [&](std::string& payload) {
                   auto r = *cat::DecodeCatalogResourceBundleSelection(payload).record;
                   edit(r);
                   const auto encoded = cat::EncodeCatalogResourceBundleSelection(r);
                   payload.assign(encoded->begin(), encoded->end());
                 });
}
}  // namespace

int main(int argc, char** argv) {
  const std::uint32_t S = st::ProofPageSizeFromArguments(argc, argv);
  const std::string serving_bin = st::ProofServingBinFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S) || serving_bin.empty()) {
    std::fprintf(stderr, "usage: --page-size {4096,...,131072} --serving-bin PATH\n");
    return 2;
  }
  std::printf("PROOF r10_resource_tamper page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r10_resource_tamper");
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("PROOF_RED r10_resource_tamper page_size=%u failures=1\nFIRST_FAILING_LINE create %s %s\n", S, created.code.c_str(),
                created.detail.c_str());
    return 1;
  }
  const auto pristine = ReadAll(fixture.database_path());
  const auto rows = FindRows(pristine, S);
  {
    st::ProofFinding f;
    f.Require(rows.artifacts.size() == 142 && rows.bundle.has_value(), "the file holds the 142 artifact rows of the admitted image and the bundle row (" +
                                                                            std::to_string(rows.artifacts.size()) + ")");
    const auto served = fixture.ServeInNewProcess(serving_bin);
    f.Require(served.first_line.rfind("SERVING state=serving ", 0) == 0, "the clean file serves: " + served.first_line);
    rep.Report("T.0 the clean file serves", f);
  }
  if (rows.artifacts.empty() || !rows.bundle) return rep.Finish("r10_resource_tamper", S, fixture);
  // The artifact with the most pages (a multi-page chain at every size: the UCA tables are megabytes).
  const auto& [leaf_page, longest] = *std::max_element(rows.artifacts.begin(), rows.artifacts.end(),
                                                       [](const auto& a, const auto& b) { return a.second.page_count < b.second.page_count; });
  const std::uint64_t head = longest.head_page_number;
  // A byte inside the head page's first RSAC fragment's DATA (past its 48-byte header): content, not structure.
  std::size_t data_byte = 0;
  {
    const auto* page = pristine.data() + head * S;
    for (std::size_t at = 128; at + 64 < S && data_byte == 0; ++at)
      if (page[at] == p::byte{'R'} && page[at + 1] == p::byte{'S'} && page[at + 2] == p::byte{'A'} && page[at + 3] == p::byte{'C'})
        data_byte = head * S + at + 48 + 10;
  }
  const auto run_case = [&](const std::string& name, const std::function<bool(Image&)>& mutate, const std::string& detail) {
    st::ProofFinding f;
    Image image = pristine;
    f.Require(mutate(image), "the mutation applies");
    WriteAll(fixture.database_path(), image);
    const auto before = st::NativeProofFixture::DigestOf(fixture.database_path());
    const auto served = fixture.ServeInNewProcess(serving_bin);
    const auto after = st::NativeProofFixture::DigestOf(fixture.database_path());
    f.Require(served.first_line.rfind("REFUSED code=SB_RESOURCE_SEED_INVALID ", 0) == 0 &&
                  served.first_line.find(" detail=" + detail + " ") != std::string::npos,
              "refused SB_RESOURCE_SEED_INVALID detail=" + detail + ": " + served.first_line);
    f.Require(before == after, "the refused open left the file byte-identical");
    WriteAll(fixture.database_path(), pristine);
    rep.Report(name + " (" + detail + ")", f);
  };
  run_case("T.1 a content byte flipped, not re-sealed", [&](Image& image) {
    image[data_byte] ^= 0x01;  // a byte of the first fragment's data
    return true;
  }, "page_seal_invalid");
  run_case("T.2 a content byte flipped and the page re-sealed", [&](Image& image) {
    image[data_byte] ^= 0x01;
    Reseal(image, S, head);
    return true;
  }, "page_hash_mismatch");
  run_case("T.3 the head's continuation made terminal, every digest re-bound", [&](Image& image) {
    if (longest.page_count < 2) return false;
    auto decoded = db::DecodeNativeResourceContentPage(std::span<const p::byte>(image.data() + head * S, S));
    if (!decoded.ok()) return false;
    std::vector<db::NativeResourceContentRow> content_rows;
    std::vector<std::string> fragments;
    fragments.reserve(decoded.page->rows.size());
    for (const auto& row : decoded.page->rows) fragments.emplace_back(row.fragment.begin(), row.fragment.end());
    for (std::size_t i = 0; i < fragments.size(); ++i)
      content_rows.push_back({decoded.page->rows[i].row_uuid, decoded.page->rows[i].version_uuid, fragments[i]});
    db::NativeResourceContentPageInput input;
    input.header = decoded.page->header;
    input.artifact_uuid = decoded.page->artifact_uuid;
    input.transaction_uuid = decoded.page->rows.front().transaction_uuid;
    input.local_transaction_id = decoded.page->rows.front().local_transaction_id;
    input.continuation = db::EncodeNativeResourceContinuation(std::nullopt);
    input.rows = content_rows;
    const auto encoded = db::EncodeNativeResourceContentPage(input);
    if (!encoded.ok()) return false;
    std::copy(encoded.bytes.begin(), encoded.bytes.end(), image.begin() + head * S);
    std::array<p::byte, 32> digest;
    std::copy(encoded.bytes.end() - 32, encoded.bytes.end(), digest.begin());
    return EditArtifact(image, S, leaf_page, longest.artifact_uuid, [&](auto& r) { r.head_sha256 = digest; });
  }, "chain_invalid");
  run_case("T.4 an artifact row's body_sha256 altered", [&](Image& image) {
    return EditArtifact(image, S, leaf_page, longest.artifact_uuid, [](auto& r) { r.body_sha256[0] ^= 1; });
  }, "body_sha256_mismatch");
  run_case("T.5 an artifact row's content_sha256 altered", [&](Image& image) {
    return EditArtifact(image, S, leaf_page, longest.artifact_uuid, [](auto& r) { r.content_sha256[0] ^= 1; });
  }, "content_sha256_mismatch");
  run_case("T.6 the bundle lists an artifact that has no row", [&](Image& image) {
    auto fresh = scratchbird::core::uuid::IssueRuntimeIdentityV7();
    if (!fresh) return false;
    return EditBundle(image, S, rows.bundle->first, [&](auto& r) { r.ordered_artifacts.front() = *fresh; });
  }, "artifact_missing");
  run_case("T.7 the bundle's cohort_sha256 altered", [&](Image& image) {
    return EditBundle(image, S, rows.bundle->first, [](auto& r) { r.cohort_sha256[0] ^= 1; });
  }, "cohort_sha256_mismatch");
  return rep.Finish("r10_resource_tamper", S, fixture);
}
