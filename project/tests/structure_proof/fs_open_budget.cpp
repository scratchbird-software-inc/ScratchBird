// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
// SEARCH_KEY: SB_FS_OPEN_BUDGET_TEST (filespace catalog step 1; owner 2026-12-07: per-profile reader buffers, the open budget is a SUM over members).
//
// The arithmetic of the multi-device open budget (server/native_open_budget.hpp), checked against an independent HAND SUM written here from the rule, not
// from the function: for a cohort (root S1 with R pages, member S2 with M pages), at all 36 ordered pairs,
//   all pages        = R + M
//   image bytes      = 8*R*S1 + 8*M*S2
//   retained bytes   = (max(512*S1, 8 MiB) + 256*R) + (max(512*S2, 8 MiB) + 256*M)
//   chain bytes      = 1024*(R + M)
//   page-zero bytes  = region(S1) + region(S2)         region(S) = 2*S at 4096, S otherwise
//   page-zero scratch= max(region(S1), region(S2))
// plus the ROOT CAUSE evidence: the hosted credential tier's workspace at (4096 root, 128 KiB member) is no longer (root page count x LARGEST leaf workspace):
// it equals the 4096-only workspace to within the member's page-zero scratch; the OLD sizing (the cohort's largest profile on the root's page count) is computed
// beside it and printed. And the refusals: a tiny ceiling, an unsupported size, a member with no pages, an overflow: each its OWN code (all distinct).
#include "native_catalog_cohort_lease_reader.hpp"
#include "native_open_budget.hpp"
#include <cinttypes>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

namespace {
namespace srv = scratchbird::server;
namespace db = scratchbird::storage::database;
namespace disk = scratchbird::storage::disk;
int failures = 0;
void Check(bool ok, const std::string& what) { if (!ok) { std::printf("FAIL %s\n", what.c_str()); ++failures; } }
constexpr std::uint32_t kSizes[6] = {4096, 8192, 16384, 32768, 65536, 131072};
// The pages the proofs create at (tests/support/native_growth_test_support.hpp SmallTotal) and a second count so root and member are not symmetric.
std::uint64_t Root(std::uint32_t s) { switch (s) { case 4096: return 1500; case 8192: return 800; case 16384: return 400; case 32768: return 300; case 65536: return 150; default: return 100; } }
std::uint64_t Member(std::uint32_t s) { return Root(s) / 2 + 37; }
std::uint64_t Region(std::uint32_t s) { return s == 4096 ? 2ull * s : s; }
std::uint64_t Floor(std::uint32_t s) { return std::max<std::uint64_t>(512ull * s, 8ull << 20); }
}  // namespace

int main() {
  std::uint32_t pairs = 0;
  std::printf("%-6s %-7s %14s %14s %14s\n", "S1", "S2", "old_cred_bytes", "new_cred_bytes", "retained");
  for (const auto s1 : kSizes) for (const auto s2 : kSizes) {
    ++pairs;
    const std::string at = " S1=" + std::to_string(s1) + " S2=" + std::to_string(s2);
    const std::uint64_t r = Root(s1), m = Member(s2);
    const srv::OpenBudgetMember cohort[2] = {{s1, r}, {s2, m}};
    const auto b = srv::ComputeOpenBudget(cohort);
    Check(b.ok(), "the budget computes" + at);
    Check(b.members == 2, "two members" + at);
    Check(b.all_pages == r + m, "all pages = R + M" + at);
    Check(b.image_bytes == 8 * r * s1 + 8 * m * s2, "image bytes = 8*R*S1 + 8*M*S2" + at);
    Check(b.retained_bytes == Floor(s1) + 256 * r + Floor(s2) + 256 * m, "retained bytes = sum of (floor(S_i) + 256*pages_i)" + at);
    Check(b.chain_backing_bytes == 1024 * (r + m), "chain bytes = 1024*(R+M)" + at);
    Check(b.page_zero_bytes == Region(s1) + Region(s2), "page-zero bytes = region(S1) + region(S2)" + at);
    Check(b.page_zero_scratch_bytes == std::max(Region(s1), Region(s2)), "page-zero scratch = the larger region" + at);
    Check(b.governed_bytes() == b.retained_bytes + b.chain_backing_bytes, "governed bytes = retained + chain" + at);
    // The single-member case is exactly what the open computed before (a one-member sum IS the old arithmetic).
    const auto one = srv::ComputeOpenBudget(std::span<const srv::OpenBudgetMember>(cohort, 1));
    Check(one.ok() && one.retained_bytes == Floor(s1) + 256 * r && one.image_bytes == 8 * r * s1 && one.chain_backing_bytes == 1024 * r, "one member = the old single-file arithmetic" + at);
    // Root cause evidence: the hosted credential tier's workspace (two readers: security + provider = relation workspace + extras).
    const auto credential = srv::OpenCredentialCatalogLimits(cohort[0], b);
    const auto* root_profile = disk::FindCanonicalFilespacePageProfileForSize(s1);
    const auto* largest_profile = disk::FindCanonicalFilespacePageProfileForSize(std::max(s1, s2));
    auto old_limits = credential;  // OLD: the largest profile of the cohort on the ROOT's base-page count
    old_limits.maximum_profile = largest_profile->uuid;
    old_limits.navigation.page_zero_bytes = 0;
    old_limits.page_zero_bytes = old_limits.page_zero_scratch_bytes = 0;
    const auto now = db::NativeCatalogRelationWorkspaceBytes(credential);
    const auto before = db::NativeCatalogRelationWorkspaceBytes(old_limits);
    // Only-root reference: the same root with the member at the root's own size.
    const srv::OpenBudgetMember alone[2] = {{s1, r}, {s1, m}};
    const auto alone_budget = srv::ComputeOpenBudget(alone);
    const auto alone_now = db::NativeCatalogRelationWorkspaceBytes(srv::OpenCredentialCatalogLimits(alone[0], alone_budget));
    Check(credential.maximum_profile == root_profile->uuid, "the workspace profile is the ROOT's (the member that holds the relations)" + at);
    Check(now != 0 && alone_now != 0, "the workspace is computable" + at);
    // The workspace depends on the member only through its page-zero scratch (one image at a time): at most one member region more than with a same-size member.
    Check(now >= alone_now && now - alone_now <= Region(std::max(s1, s2)), "the workspace grows with a larger member by at most its page-zero scratch (not by a page count times its size)" + at);
    Check(s2 <= s1 || before > now, "the OLD (largest-profile) sizing was larger than the per-member one for a larger member" + at);
    std::printf("%-6u %-7u %14" PRIu64 " %14" PRIu64 " %14" PRIu64 "\n", s1, s2, static_cast<std::uint64_t>(before), static_cast<std::uint64_t>(now), b.retained_bytes);
    // The scan tier the same way (scale 1 and 4).
    for (const std::uint32_t scale : {1u, 4u}) {
      const auto scan = srv::OpenScanCatalogLimits(cohort[0], b, scale);
      const auto scan_alone = srv::OpenScanCatalogLimits(alone[0], alone_budget, scale);
      Check(scan.maximum_profile == root_profile->uuid && scan.maximum_devices == 2, "the scan tier's profile and device count" + at);
      const auto sw = db::NativeCatalogCohortWorkspaceBytes(scan), sa = db::NativeCatalogCohortWorkspaceBytes(scan_alone);
      Check(sw != 0 && sa != 0 && (sw > sa ? sw - sa : sa - sw) <= 8 * Region(std::max(s1, s2)), "the scan workspace does not grow by a page count times the member's size (scale " + std::to_string(scale) + ")" + at);
    }
  }
  Check(pairs == 36, "36 ordered pairs");

  // A three-member cohort, and the order of members does not matter to the sums.
  {
    const srv::OpenBudgetMember a[3] = {{4096, 1500}, {131072, 100}, {16384, 400}};
    const srv::OpenBudgetMember b[3] = {{16384, 400}, {4096, 1500}, {131072, 100}};
    const auto x = srv::ComputeOpenBudget(a), y = srv::ComputeOpenBudget(b);
    Check(x.ok() && y.ok() && x.retained_bytes == y.retained_bytes && x.image_bytes == y.image_bytes && x.page_zero_bytes == y.page_zero_bytes &&
              x.page_zero_scratch_bytes == y.page_zero_scratch_bytes && x.all_pages == 2000,
          "a three-member cohort: the sums do not depend on the order");
    Check(x.retained_bytes == Floor(4096) + 256 * 1500 + Floor(131072) + 256 * 100 + Floor(16384) + 256 * 400, "three-member retained sum by hand");
  }

  // Refusals: each its own code.
  std::set<std::string> codes;
  const auto refused = [&](const srv::OpenBudget& b, srv::OpenBudgetError e, const std::string& what) {
    Check(!b.ok() && b.error == e, what + ": refused with the expected cause");
    Check(std::string(srv::OpenBudgetErrorCode(e)).rfind("DATABASE.OPEN_NATIVE_BUDGET_", 0) == 0, what + ": its code is in the budget family");
    codes.insert(srv::OpenBudgetErrorCode(e));
  };
  {
    const srv::OpenBudgetMember c[2] = {{4096, 1500}, {131072, 100}};
    const auto fine = srv::ComputeOpenBudget(c);
    refused(srv::ComputeOpenBudget(c, 1), srv::OpenBudgetError::ceiling_exceeded, "a deliberately tiny ceiling (1 byte)");
    refused(srv::ComputeOpenBudget(c, fine.governed_bytes() - 1), srv::OpenBudgetError::ceiling_exceeded, "a ceiling one byte under the exact need");
    Check(srv::ComputeOpenBudget(c, fine.governed_bytes()).ok(), "a ceiling exactly at the need admits");
    Check(srv::ComputeOpenBudget(c, 0).ok(), "no ceiling (0) admits");
    const srv::OpenBudgetMember bad_size[2] = {{4096, 1500}, {5000, 100}};
    refused(srv::ComputeOpenBudget(bad_size), srv::OpenBudgetError::page_profile_unsupported, "an unsupported page size");
    const srv::OpenBudgetMember no_pages[2] = {{4096, 1500}, {8192, 0}};
    refused(srv::ComputeOpenBudget(no_pages), srv::OpenBudgetError::no_pages, "a member with no pages");
    refused(srv::ComputeOpenBudget(std::span<const srv::OpenBudgetMember>{}), srv::OpenBudgetError::no_pages, "no members at all");
    const srv::OpenBudgetMember huge[2] = {{4096, UINT64_MAX / 8 / 4096 + 1}, {8192, 10}};
    refused(srv::ComputeOpenBudget(huge), srv::OpenBudgetError::overflow, "an image bound that does not fit in 64 bits");
    const srv::OpenBudgetMember sum_overflow[2] = {{4096, UINT64_MAX / 8 / 4096}, {4096, UINT64_MAX / 8 / 4096}};
    refused(srv::ComputeOpenBudget(sum_overflow), srv::OpenBudgetError::overflow, "a sum of members that does not fit in 64 bits");
  }
  Check(codes.size() == 4, "the four refusal causes have four distinct codes");
  if (failures) { std::printf("FS_OPEN_BUDGET RED failures=%d\n", failures); return 1; }
  std::printf("FS_OPEN_BUDGET GREEN pairs=%u\n", pairs);
  return 0;
}
