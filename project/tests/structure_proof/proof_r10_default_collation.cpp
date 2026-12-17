// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R10_DEFAULT_COLLATION (owner ruling B1, 2026-12-16: native create selects SB_UCA_17_TERTIARY as the
// database's UTF-8 default collation; SB_NATIVE_UTF8_DEFAULT_UCA_TERTIARY).
//
// At one page size S, a PRODUCTION-created file, served by the production open in a NEW process (no resource pack root configured):
//   D.1 the database's default pair resolves through the engine's lookup with NO collation given (the charset's default in this
//       database), to the default collation the served facts hold, with comparison profile 4 (UCA 17 root, tertiary strength), case and
//       accent sensitive, and the database's own UCA table
//   D.2 the default compares through UCA, not by bytes: through the datatype comparison with that collation, every pair below orders
//       as UCA tertiary orders it, and each of the first three is the REVERSE of the byte order (so a binary default fails here):
//         "a" < "B", "ä" (a-umlaut) < "b", "Zebra" > "apple", "a" < "A" (tertiary: case differs, lower first), "a" == "a"
// Shared-code limit: the expected orders are UCA's published root order for these letters, not computed by ScratchBird.
#include "growth_proof_main.hpp"
#include "resource_proof_served_child.hpp"

#include "core/datatypes/datatype_operations.hpp"
#include "core/resources/collation_profile.hpp"

#include <cstdio>
#include <string>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
namespace eng = scratchbird::engine::internal_api;
namespace dt = scratchbird::core::datatypes;
namespace r = scratchbird::core::resources;

// The CHILD: resolve the default with a nil collation, then compare through it. Prints DEFAULT and ORDER lines; 0 when every check holds.
int DefaultCollation(const eng::EngineRequestContext& context) {
  const auto& defaults = context.native_served_facts->text_defaults;
  const auto pair = eng::LookupEngineTextResourcePair(context, defaults.charset_uuid, scratchbird::core::platform::Uuid{});
  const bool resolved = pair.ok && pair.collation.resource_uuid == defaults.collation_uuid;
  const unsigned profile = static_cast<unsigned>(pair.collation.comparison_profile);
  std::printf("DEFAULT ok=%d resolved=%d profile=%u default_for_parent=%d ci=%d ai=%d table=%d own_table=%d code=%s\n", pair.ok ? 1 : 0,
              resolved ? 1 : 0, profile, pair.collation.default_for_parent ? 1 : 0, pair.collation.case_insensitive ? 1 : 0,
              pair.collation.accent_insensitive ? 1 : 0, pair.collation.unicode_collation ? 1 : 0,
              pair.collation.unicode_collation && pair.collation.unicode_collation.get() == defaults.unicode_collation.get() ? 1 : 0,
              pair.ok ? "none" : pair.diagnostic.message_key.c_str());
  if (!resolved || pair.collation.comparison_profile != r::CollationProfile::uca17_root_tertiary || !pair.collation.default_for_parent ||
      pair.collation.case_insensitive || pair.collation.accent_insensitive || !pair.collation.unicode_collation ||
      pair.collation.unicode_collation.get() != defaults.unicode_collation.get())
    return 20;
  const auto seed = eng::TextSeedFromResource(pair.collation);
  struct Case { const char* left; const char* right; int uca; int bytes; };
  const Case cases[] = {{"a", "B", -1, 1}, {"\xc3\xa4", "b", -1, 1}, {"Zebra", "apple", 1, -1}, {"a", "A", -1, 1}, {"a", "a", 0, 0}};
  int rc = 0;
  for (const auto& c : cases) {
    dt::DatatypeComparisonRequest request;
    request.left.type_id = request.right.type_id = dt::CanonicalTypeId::character;
    request.left.encoded_value = c.left;
    request.right.encoded_value = c.right;
    request.text_seed = seed;
    const auto result = dt::CompareDatatypeValues(request);
    const int got = !result.ok() ? 99 : (result.comparison > 0) - (result.comparison < 0);
    const int bytes = (std::string(c.left) > std::string(c.right)) - (std::string(c.left) < std::string(c.right));
    std::printf("ORDER left=%s right=%s got=%d uca=%d bytes=%d status=%s\n", c.left, c.right, got, c.uca, bytes,
                result.ok() ? "ok" : result.diagnostic.message_key.c_str());
    if (got != c.uca || bytes != c.bytes) rc = 21;
  }
  return rc;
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
std::string LineOf(const std::string& out, const std::string& tag) {
  const auto at = out.find(tag);
  return at == std::string::npos ? std::string() : out.substr(at, out.find('\n', at) - at);
}
}  // namespace

int main(int argc, char** argv) {
  if (argc >= 3 && std::string_view(argv[1]) == "child")
    return st::resource_proof::ServedChild(argv[2], {}, [](const eng::EngineRequestContext& context) { return DefaultCollation(context); });
  const std::uint32_t S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,...,131072}\n");
    return 2;
  }
  std::printf("PROOF r10_default_collation page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r10_default_collation");
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("PROOF_RED r10_default_collation page_size=%u failures=1\nFIRST_FAILING_LINE create %s %s\n", S, created.code.c_str(),
                created.detail.c_str());
    return 1;
  }
  int status = 0;
  const auto out = Run("'" + std::string(argv[0]) + "' child '" + fixture.database_path().string() + "'", &status);
  {
    st::ProofFinding f;
    const auto line = LineOf(out, "DEFAULT ");
    f.Require(line.find("DEFAULT ok=1 resolved=1 profile=4 default_for_parent=1 ci=0 ai=0 table=1 own_table=1 ") == 0,
              "the nil-collation lookup resolves the UCA 17 tertiary default with the database's own table: " +
                  (line.empty() ? out.substr(0, 400) : line));
    rep.Report("D.1 the default UTF-8 collation is SB_UCA_17_TERTIARY (profile 4)", f);
  }
  {
    st::ProofFinding f;
    unsigned lines = 0;
    for (std::size_t at = out.find("ORDER "); at != std::string::npos; at = out.find("ORDER ", at + 1)) {
      ++lines;
      f.Note(out.substr(at, out.find('\n', at) - at));
    }
    f.Require(status == 0 && lines == 5, "every pair orders as UCA tertiary, against the byte order (exit " + std::to_string(status) +
                                             ", " + std::to_string(lines) + " ORDER lines)");
    rep.Report("D.2 the default compares through UCA, not by bytes", f);
  }
  return rep.Finish("r10_default_collation", S, fixture);
}
