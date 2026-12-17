// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R10_RESOURCE_DECODE (collation in the database, owner 2026-12-15 Q1: the WHOLE initial resource pack is
// stored in every new native database).
//
// An INDEPENDENT OFFLINE decode of a PRODUCTION-created file at one page size S. Nothing of the engine reads the bytes: the file is read
// with pread, page headers by their fixed offsets, the page seal with OpenSSL directly, the RSAC v1 framing and body by hand.
//   D.1 the resource content pages (page type 0x0014) form ONE contiguous extent right after the control block (the first is not page 0,
//       none lies past the last), and every such page's trailer is SHA-256 of the page with only the trailer zeroed
//   D.2 every RSAC v1 fragment found in those pages has a well-formed header, each page holds the fragments of ONE artifact, and every
//       artifact's fragments are complete (indexes 0..count-1, each once, consistent totals and lengths), in increasing order on the pages
//   D.3 the reassembled bodies decode (family, five length-prefixed fields, content length) and the artifacts are EXACTLY the pack's
//       admitted image: every file a RESOURCE_SEED_MANIFEST.csv row's source patterns name (derived here by hand), once per row, with that
//       row's catalog rows and create-time action, content byte-identical to the pack's file
// Shared-code limit: the file is created by the production create (that is the subject); the pack files are the comparison oracle.
#include "growth_proof_main.hpp"
#include "native_database_create_fixture.hpp"

#include <openssl/evp.h>

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
using Bytes = std::vector<unsigned char>;

std::uint64_t Le(const unsigned char* p, unsigned width) {
  std::uint64_t v = 0;
  for (unsigned i = 0; i < width; ++i) v |= std::uint64_t{p[i]} << (8 * i);
  return v;
}
bool Sha256(const unsigned char* data, std::size_t n, unsigned char out[32]) {
  unsigned int len = 0;
  return EVP_Digest(data, n, out, &len, EVP_sha256(), nullptr) == 1 && len == 32;
}
std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream s;
  s << in.rdbuf();
  return s.str();
}
struct Fragment {
  std::uint64_t total = 0, page = 0;
  std::uint32_t count = 0;
  std::string data;
};
}  // namespace

int main(int argc, char** argv) {
  const std::uint32_t S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r10_resource_decode page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r10_resource_decode");
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("PROOF_RED r10_resource_decode page_size=%u failures=1\nFIRST_FAILING_LINE create %s %s\n", S, created.code.c_str(),
                created.detail.c_str());
    return 1;
  }
  const int fd = ::open(fixture.database_path().c_str(), O_RDONLY);
  const auto bytes = static_cast<std::uint64_t>(::lseek(fd, 0, SEEK_END));
  const std::uint64_t pages = bytes / S;
  Bytes page(S);
  std::vector<std::uint64_t> content;
  std::map<std::array<unsigned char, 16>, std::map<std::uint32_t, Fragment>> artifacts;
  std::uint64_t fragments = 0;
  st::ProofFinding seals, framing;
  for (std::uint64_t n = 0; n < pages; ++n) {
    if (::pread(fd, page.data(), S, static_cast<off_t>(n * S)) != static_cast<ssize_t>(S)) {
      seals.Require(false, "page " + std::to_string(n) + " reads");
      break;
    }
    if (std::memcmp(page.data(), "SBPGV002", 8) != 0 || Le(page.data() + 16, 4) != 0x14) continue;
    content.push_back(n);
    seals.Require(Le(page.data() + 12, 4) == S && Le(page.data() + 72, 8) == n && Le(page.data() + 80, 8) == 1,
                  "content page " + std::to_string(n) + ": header size, number and generation 1");
    Bytes zeroed(page);
    std::fill(zeroed.end() - 32, zeroed.end(), 0);
    unsigned char digest[32];
    seals.Require(Sha256(zeroed.data(), zeroed.size(), digest) && std::memcmp(digest, page.data() + S - 32, 32) == 0,
                  "content page " + std::to_string(n) + ": trailer = SHA-256 with the trailer zeroed");
    // RSAC fragments: a header "RSAC" v1, flags 0, UUIDv7, total, index, count, length (1..1024), reserved 0, then the data.
    std::set<std::array<unsigned char, 16>> owners;
    std::int64_t last_index = -1;
    for (std::size_t at = 128; at + 48 <= S - 32;) {
      const unsigned char* h = page.data() + at;
      if (std::memcmp(h, "RSAC", 4) != 0 || Le(h + 4, 2) != 1 || Le(h + 6, 2) != 0 || Le(h + 44, 4) != 0 || (h[14] >> 4) != 7 ||
          (h[16] & 0xc0) != 0x80) {
        ++at;
        continue;
      }
      const auto total = Le(h + 24, 8), index = Le(h + 32, 4), count = Le(h + 36, 4), length = Le(h + 40, 4);
      if (!total || !length || length > 1024 || at + 48 + length > S - 32 || count != (total + 1023) / 1024 || index >= count ||
          length != std::min<std::uint64_t>(1024, total - index * 1024)) {
        ++at;
        continue;
      }
      std::array<unsigned char, 16> id;
      std::copy_n(h + 8, 16, id.begin());
      owners.insert(id);
      framing.Require(static_cast<std::int64_t>(index) > last_index, "page " + std::to_string(n) + ": fragments in increasing order");
      last_index = static_cast<std::int64_t>(index);
      Fragment f{total, n, static_cast<std::uint32_t>(count), std::string(reinterpret_cast<const char*>(h + 48), length)};
      framing.Require(artifacts[id].emplace(static_cast<std::uint32_t>(index), std::move(f)).second, "a fragment is stored once");
      ++fragments;
      at += 48 + length;
    }
    framing.Require(owners.size() == 1, "content page " + std::to_string(n) + " holds the fragments of exactly one artifact");
  }
  ::close(fd);
  {
    st::ProofFinding f;
    f.Require(!content.empty(), "the file holds resource content pages");
    if (!content.empty()) {
      f.Require(content.front() > 1, "the extent does not start at page zero's region");
      f.Require(content.back() - content.front() + 1 == content.size(), "the content pages are one contiguous extent");
      f.Note("content pages " + std::to_string(content.size()) + " first " + std::to_string(content.front()) + " last " +
             std::to_string(content.back()) + " of " + std::to_string(pages) + " (file " + std::to_string(bytes) + " bytes)");
    }
    f.Merge(seals);
    rep.Report("D.1 one contiguous extent of sealed 0x0014 pages", f);
  }
  // Reassemble and decode by hand: (canonical path, required catalog rows, create-time action) -> content, as a multiset (one path may
  // be admitted by two manifest families: a stored artifact each).
  std::multimap<std::string, std::pair<std::string, std::string>> decoded;  // path -> (rows|action, content)
  {
    st::ProofFinding f = framing;
    for (const auto& [id, parts] : artifacts) {
      const auto& first = parts.begin()->second;
      bool complete = parts.size() == first.count && parts.begin()->first == 0 && parts.rbegin()->first == first.count - 1;
      std::string body;
      std::uint64_t previous_page = 0;
      for (const auto& [index, frag] : parts) {
        complete = complete && frag.total == first.total && frag.count == first.count && frag.page >= previous_page;
        previous_page = frag.page;
        body += frag.data;
      }
      f.Require(complete && body.size() == first.total, "an artifact's fragments are complete and in page order");
      if (body.size() < 4) continue;
      const auto* b = reinterpret_cast<const unsigned char*>(body.data());
      std::size_t pos = 4;
      std::vector<std::string> fields;
      bool ok = Le(b + 2, 2) == 0 && Le(b, 2) < 16;
      for (int i = 0; i < 5 && ok; ++i) {
        if (body.size() - pos < 4) { ok = false; break; }
        const auto len = Le(b + pos, 4);
        pos += 4;
        if (len > body.size() - pos) { ok = false; break; }
        fields.emplace_back(body.substr(pos, len));
        pos += len;
      }
      ok = ok && body.size() - pos >= 8 && Le(b + pos, 8) == body.size() - pos - 8;
      f.Require(ok, "an artifact body decodes (family, five fields, content length)");
      if (ok) decoded.emplace(fields[0], std::make_pair(fields[2] + "|" + fields[3], body.substr(pos + 8)));
    }
    f.Note("fragments " + std::to_string(fragments) + " artifacts " + std::to_string(artifacts.size()));
    rep.Report("D.2 RSAC v1 fragments: well formed, complete, one artifact per page", f);
  }
  {
    // The expected cohort, derived here from the pack's RESOURCE_SEED_MANIFEST.csv: every file each row's source patterns name (`*` within
    // one file name; `dir/**/pattern` = every file below dir whose name matches), once per row. Files RESOURCE_SEED_ARTIFACTS.csv lists
    // that no manifest row admits are NOT part of the admitted image (counted and noted, never stored: the RSAC family has no "none").
    st::ProofFinding f;
    const std::filesystem::path pack = st::DefaultNativeFixtureResourcePackRoot();
    namespace fs = std::filesystem;
    const auto match = [](const std::string& name, const std::string& pattern) {
      const auto star = pattern.find('*');
      if (star == std::string::npos) return name == pattern;
      const auto prefix = pattern.substr(0, star), suffix = pattern.substr(star + 1);
      return name.size() >= prefix.size() + suffix.size() && name.starts_with(prefix) && name.ends_with(suffix);
    };
    std::multimap<std::string, std::string> expected;  // path -> rows|action
    std::ifstream manifest(pack / "RESOURCE_SEED_MANIFEST.csv");
    std::string line;
    std::getline(manifest, line);
    while (std::getline(manifest, line)) {
      if (line.empty()) continue;
      std::vector<std::string> cells;
      std::stringstream ss(line);
      for (std::string cell; std::getline(ss, cell, ',');) cells.push_back(cell);
      if (cells.size() < 4) { f.Require(false, "a manifest row has its cells: " + line); continue; }
      std::stringstream patterns(cells[1]);
      for (std::string pattern; std::getline(patterns, pattern, ';');) {
        std::vector<std::string> found;
        if (const auto at = pattern.find("**/"); at != std::string::npos) {
          const auto base = pack / pattern.substr(0, at);
          const auto file = pattern.substr(at + 3);
          if (fs::is_directory(base))
            for (const auto& e : fs::recursive_directory_iterator(base))
              if (e.is_regular_file() && match(e.path().filename().string(), file)) found.push_back(fs::relative(e.path(), pack).generic_string());
        } else if (pattern.find('*') != std::string::npos) {
          const fs::path rel(pattern);
          if (fs::is_directory(pack / rel.parent_path()))
            for (const auto& e : fs::directory_iterator(pack / rel.parent_path()))
              if (e.is_regular_file() && match(e.path().filename().string(), rel.filename().string()))
                found.push_back(fs::relative(e.path(), pack).generic_string());
        } else if (fs::is_regular_file(pack / pattern)) {
          found.push_back(pattern);
        }
        for (const auto& path : found) expected.emplace(path, cells[2] + "|" + cells[3]);
      }
    }
    std::size_t identical = 0;
    for (const auto& [path, meta] : expected) {
      bool hit = false;
      const auto content = ReadFile(pack / path);
      for (auto [it, end] = decoded.equal_range(path); it != end; ++it)
        if (it->second.first == meta && it->second.second == content) { hit = true; break; }
      f.Require(hit, "the admitted artifact is stored byte for byte with its manifest row: " + path + " (" + meta + ")");
      identical += hit;
    }
    f.Require(!expected.empty() && decoded.size() == expected.size() && identical == expected.size(),
              "the database holds exactly the manifest-admitted artifacts (" + std::to_string(expected.size()) + "), all byte-identical");
    std::ifstream csv(pack / "RESOURCE_SEED_ARTIFACTS.csv");
    std::getline(csv, line);
    std::size_t listed = 0, unadmitted = 0;
    while (std::getline(csv, line))
      if (!line.empty()) { ++listed; unadmitted += expected.count(line.substr(0, line.find(','))) == 0; }
    f.Note("admitted " + std::to_string(expected.size()) + " decoded " + std::to_string(decoded.size()) + " identical " +
           std::to_string(identical) + "; RESOURCE_SEED_ARTIFACTS.csv lists " + std::to_string(listed) + ", of which " +
           std::to_string(unadmitted) + " no manifest row admits (not stored)");
    rep.Report("D.3 the stored artifacts are exactly the pack's admitted image, byte for byte", f);
  }
  return rep.Finish("r10_resource_decode", S, fixture);
}
