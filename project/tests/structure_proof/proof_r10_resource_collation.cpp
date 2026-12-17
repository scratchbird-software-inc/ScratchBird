// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R10_RESOURCE_COLLATION (collation in the database, owner 2026-12-15 Q1: the UCA 17 tables come from
// the DATABASE).
//
// At one page size S, a PRODUCTION-created file, served by the production open in a NEW process (no resource pack root configured):
//   C.1 the open loaded the resources and the engine's text-resource lookup for the database's default returns the collation table the
//       open compiled from the file's bytes (the same object the served facts hold)
//   C.2 the official Unicode 17 CollationTest_NON_IGNORABLE_SHORT rows (digest checked), through THAT table, at all four strengths:
//       every sort key non-decreasing in file order, Compare agreeing with the keys, the 30 non-scalar rows refused atomically,
//       208040 scalar rows
// Shared-code limit: the oracle is Unicode's file (not ScratchBird's); the table, its loader and the lookup are the production code.
#include "growth_proof_main.hpp"
#include "hash_digest.hpp"
#include "resource_proof_served_child.hpp"

#include <array>
#include <fstream>
#include <sstream>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
namespace r = scratchbird::core::resources;
using S = r::UnicodeNormalizationStatus;
using Level = r::UnicodeCollationStrength;

std::string Utf8(std::uint32_t c) {
  std::string out;
  if (c < 0x80) out += static_cast<char>(c);
  else if (c < 0x800) { out += static_cast<char>(0xc0 | (c >> 6)); out += static_cast<char>(0x80 | (c & 0x3f)); }
  else if (c < 0x10000) {
    out += static_cast<char>(0xe0 | (c >> 12)); out += static_cast<char>(0x80 | ((c >> 6) & 0x3f)); out += static_cast<char>(0x80 | (c & 0x3f));
  } else {
    out += static_cast<char>(0xf0 | (c >> 18)); out += static_cast<char>(0x80 | ((c >> 12) & 0x3f));
    out += static_cast<char>(0x80 | ((c >> 6) & 0x3f)); out += static_cast<char>(0x80 | (c & 0x3f));
  }
  return out;
}
// A CollationTest line: hex scalars up to ';' or end. Surrogates are encoded as their (ill-formed) three-byte sequence on purpose.
std::string Sequence(const std::string& line, bool* valid) {
  std::istringstream in(line.substr(0, line.find(';')));
  std::string hex, out;
  *valid = true;
  while (in >> hex) {
    const auto c = static_cast<std::uint32_t>(std::stoul(hex, nullptr, 16));
    if (c >= 0xd800 && c <= 0xdfff) *valid = false;
    out += Utf8(c);
  }
  return out;
}
const char* Arg(int argc, char** argv, std::string_view key) {
  for (int i = 1; i + 1 < argc; ++i)
    if (key == argv[i]) return argv[i + 1];
  return nullptr;
}

// The oracle, run by the CHILD on the table the lookup returned. Prints ORACLE ... and returns 0 when every row holds.
int Oracle(const r::UnicodeCollationData& data, const std::string& oracle_path) {
  std::ifstream in(oracle_path, std::ios::binary);
  std::ostringstream s;
  s << in.rdbuf();
  const auto bytes = s.str();
  const auto hash = scratchbird::core::hash::ComputeSha256Digest(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
  if (!hash.ok() || scratchbird::core::hash::HexLower(hash.digest) != "06a8d9d2191574c74623f66af960682feadeb714a9fa12ab4657c425f8683f53") {
    std::printf("ORACLE digest_mismatch\n");
    return 10;
  }
  std::istringstream lines(bytes);
  std::string line, previous;
  std::array<std::string, 4> previous_keys;
  unsigned rows = 0, rejected = 0, order_violations = 0, compare_mismatches = 0, refused = 0, nonatomic = 0;
  while (std::getline(lines, line)) {
    if (line.empty() || line.front() == '#') continue;
    bool valid = true;
    const auto text = Sequence(line, &valid);
    if (!valid) {
      ++rejected;
      std::string unchanged = "sentinel";
      if (data.MakeSortKey(text, Level::identical, {4096, 4096}, &unchanged) != S::invalid_utf8 || unchanged != "sentinel") ++nonatomic;
      continue;
    }
    ++rows;
    for (unsigned i = 0; i < 4; ++i) {
      std::string key;
      const auto level = static_cast<Level>(i + 1);
      if (data.MakeSortKey(text, level, {4096, 4096}, &key) != S::ok) { ++refused; continue; }
      if (rows > 1 && previous_keys[i] > key) ++order_violations;
      int comparison = 99;
      if (rows > 1 && (data.Compare(previous, text, level, {4096, 4096}, &comparison) != S::ok ||
                       comparison != ((previous_keys[i] > key) - (previous_keys[i] < key))))
        ++compare_mismatches;
      previous_keys[i] = std::move(key);
    }
    previous = text;
  }
  std::printf("ORACLE rows=%u rejected=%u order_violations=%u compare_mismatches=%u refused=%u nonatomic=%u\n", rows, rejected,
              order_violations, compare_mismatches, refused, nonatomic);
  return rows == 208040 && rejected == 30 && order_violations == 0 && compare_mismatches == 0 && refused == 0 && nonatomic == 0 ? 0 : 11;
}
std::string Run(const std::string& command, int* status) {
  std::string out;
  std::FILE* pipe = ::popen((command + " 2>&1").c_str(), "r");
  if (!pipe) { *status = -1; return out; }
  char chunk[4096];
  std::size_t got;
  while ((got = std::fread(chunk, 1, sizeof chunk, pipe)) > 0) out.append(chunk, got);
  const int raw = ::pclose(pipe);
  *status = WIFEXITED(raw) ? WEXITSTATUS(raw) : 128;
  return out;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc >= 4 && std::string_view(argv[1]) == "child")
    return st::resource_proof::ServedChild(argv[2], [&](const r::UnicodeCollationData& data) { return Oracle(data, argv[3]); });
  const std::uint32_t S = st::ProofPageSizeFromArguments(argc, argv);
  const char* oracle = Arg(argc, argv, "--oracle");
  if (!d::FindCanonicalFilespacePageProfileForSize(S) || oracle == nullptr) {
    std::fprintf(stderr, "usage: --page-size {4096,...,131072} --oracle CollationTest_NON_IGNORABLE_SHORT.txt\n");
    return 2;
  }
  std::printf("PROOF r10_resource_collation page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r10_resource_collation");
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("PROOF_RED r10_resource_collation page_size=%u failures=1\nFIRST_FAILING_LINE create %s %s\n", S, created.code.c_str(),
                created.detail.c_str());
    return 1;
  }
  int status = 0;
  const auto out = Run("'" + std::string(argv[0]) + "' child '" + fixture.database_path().string() + "' '" + oracle + "'", &status);
  {
    st::ProofFinding f;
    const auto at = out.find("RESOURCES ");
    const auto line = at == std::string::npos ? std::string() : out.substr(at, out.find('\n', at) - at);
    f.Require(line.find(" artifacts=142 ") != std::string::npos && line.find(" tables=1 ") != std::string::npos &&
                  line.find(" lookup_ok=1 ") != std::string::npos && line.find(" lookup_table=1 ") != std::string::npos,
              "the lookup returns the table the open compiled from the file: " + (line.empty() ? out.substr(0, 400) : line));
    rep.Report("C.1 the default's lookup carries the database's own UCA table", f);
  }
  {
    st::ProofFinding f;
    const auto at = out.find("ORACLE ");
    const auto line = at == std::string::npos ? std::string() : out.substr(at, out.find('\n', at) - at);
    f.Require(status == 0 && line.find("rows=208040 rejected=30 order_violations=0 compare_mismatches=0 refused=0 nonatomic=0") !=
                                 std::string::npos,
              "CollationTest holds at all four strengths through the loaded table (exit " + std::to_string(status) + "): " + line);
    f.Note(line);
    rep.Report("C.2 Unicode 17 CollationTest through the database's table, four strengths", f);
  }
  return rep.Finish("r10_resource_collation", S, fixture);
}
