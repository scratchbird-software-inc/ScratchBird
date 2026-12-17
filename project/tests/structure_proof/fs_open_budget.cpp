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
// Page counts for the member-sum checks below: the proofs' pre-resource-pack totals, i.e. tests/support/native_growth_test_support.hpp MemberTotal
// (a member filespace carries no pack), and a second count so root and member are not symmetric. OLD comment (stale since 2026-12-15, when
// SmallTotal gained the resource content extent): "The pages the proofs create at (... SmallTotal)". The measured rows below are independent of these.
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
  // OLD (P5a round 1, withdrawn): a PRODUCTION_CEILING block admitting cohorts by their GOVERNED bytes against the 512 MiB pool limit (the wrong quantity,
  // Finding 1). NEW (P5a-1, SB_OPEN_STAGE_MODEL): the stage model (ComputeOpenStagePeak) against the RECORDED reservations of real opens. The oracle is a
  // reservation trace taken 2026-12-12 in the production open (a temporary probe in ServerProcessCryptoOwner::AcquireNativeBootstrapResource, since
  // removed): every native-storage reservation's bytes and the page-buffer demand (live + reserved-unused) after it, at all six sizes, for the proofs'
  // one-member database and the two-member reopen (member 2S, 65536 at 131072). The bytes below are those reservations; `peak` is the LARGEST recorded
  // demand (the measured peak, not computed here). The model must equal it, and name verification as the peak stage, at all twelve.
  // RE-MEASURED 2026-12-16 (owner ruling D; SB_PAGE_ZERO_RESOURCE_RESERVATION), the same way: a temporary probe in AcquireNativeBootstrapResource (since
  // removed) during proof_r3_open_ceiling at all six sizes. The databases now carry the stored resource pack (SmallTotal = MemberTotal + the content
  // extent), and each open has an 18th reservation, the resource stage (the 13th figure below, after the verification): base + capture + verification +
  // resources is the largest demand at all twelve, so the peak stage is now resource_artifacts. OLD rows (2026-12-12, no resource stage; resources 0):
  // {4096, 1, {65536, 35090432, 20911885, 723000, 2382274, 21236445, 723000, 24455394, 4740443, 82910, 78569536, 9990144}, 140425392ull},
  // {4096, 2, {65536, 35909632, 20915773, 723000, 2390578, 21240333, 723000, 25282898, 4747126, 83035, 80207936, 9990144}, 142893563ull},
  // {8192, 1, {65536, 34373632, 18790205, 723000, 3049610, 19815373, 723000, 24162044, 4659355, 82910, 77135936, 9273344}, 136772832ull},
  // {8192, 2, {65536, 34783232, 18810477, 723000, 3074298, 19835645, 723000, 24596332, 4665926, 83035, 77955136, 9273344}, 138028475ull},
  // {16384, 1, {65536, 33964032, 19082109, 723000, 4446298, 20863757, 723000, 24841301, 4620379, 82910, 76316736, 8863744}, 136553440ull},
  // {16384, 2, {65536, 34271232, 19118765, 723000, 4495562, 20900413, 723000, 25197765, 4626838, 83035, 76931136, 17149952}, 137518155ull},
  // {32768, 1, {65536, 33861632, 19274749, 723000, 7235898, 24266465, 723000, 27136002, 4603579, 82910, 76111936, 17149952}, 139632148ull},
  // {32768, 2, {65536, 34015232, 19344173, 723000, 7334314, 24335889, 723000, 27388018, 4610038, 83035, 76419136, 33773568}, 140168831ull},
  // {65536, 1, {65536, 33708032, 34271037, 723000, 12822690, 42374013, 723000, 31682040, 4595403, 82910, 75804736, 33773568}, 157270720ull},
  // {65536, 2, {65536, 33810432, 34405997, 723000, 13019410, 42508973, 723000, 31981160, 4601862, 83035, 76009536, 67276800}, 157719339ull},
  // {131072, 1, {65536, 33656832, 66289725, 723000, 23988514, 82481853, 723000, 41056447, 4591707, 82910, 75702336, 67276800}, 197221264ull},
  // {131072, 2, {65536, 33810432, 66293613, 723000, 24054162, 82485741, 723000, 41275695, 4598166, 83035, 76009536, 67276800}, 197692411ull},

  {
    struct Row { std::uint32_t s; int members; srv::OpenStageInputs in; std::uint64_t peak; };
    const Row rows[] = {
      {4096, 1, {65536, 56272896, 20911885, 723000, 2382274, 21236445, 723000, 45637858, 5022678, 86560, 120934464, 31172608, 60284941}, 264539960ull},
      {4096, 2, {65536, 57092096, 20915773, 723000, 2390578, 21240333, 723000, 46465362, 5029361, 86685, 122572864, 31172608, 60284941}, 267008131ull},
      {8192, 1, {65536, 42744832, 18790205, 723000, 3049610, 19815373, 723000, 32533244, 4851206, 86560, 93878336, 17644544, 60289037}, 222367320ull},
      {8192, 2, {65536, 43154432, 18810477, 723000, 3074298, 19835645, 723000, 32967532, 4857777, 86685, 94697536, 17644544, 60289037}, 223622963ull},
      {16384, 1, {65536, 37772288, 19082109, 723000, 4446298, 20863757, 723000, 28649557, 4794086, 86560, 83933248, 12672000, 60297229}, 208449144ull},
      {16384, 2, {65536, 38079488, 19118765, 723000, 4495562, 20900413, 723000, 29006021, 4800545, 86685, 84547648, 17149952, 60297229}, 209413859ull},
      {32768, 1, {65536, 35787776, 19274749, 723000, 7235898, 24266465, 723000, 29062146, 4773142, 86560, 79964224, 19076096, 60313613}, 205893756ull},
      {32768, 2, {65536, 35941376, 19344173, 723000, 7334314, 24335889, 723000, 29314162, 4779601, 86685, 80271424, 33773568, 60313613}, 206430439ull},
      {65536, 1, {65536, 34692096, 34271037, 723000, 12822690, 42374013, 723000, 32666104, 4763734, 86560, 77772864, 34757632, 60346381}, 220737624ull},
      {65536, 2, {65536, 34794496, 34405997, 723000, 13019410, 42508973, 723000, 32965224, 4770305, 86685, 77977664, 67276800, 60346381}, 221186355ull},
      {131072, 1, {65536, 34212864, 66289725, 723000, 23988514, 82481853, 723000, 41612479, 4759590, 86560, 76814400, 67832832, 60411917}, 259469160ull},
      {131072, 2, {65536, 34366464, 66293613, 723000, 24054162, 82485741, 723000, 41831727, 4766049, 86685, 77121600, 67832832, 60411917}, 259940307ull},
    };
    for (const auto& r : rows) {
      const auto m = srv::ComputeOpenStagePeak(r.in);
      const std::string at = "S=" + std::to_string(r.s) + " members=" + std::to_string(r.members);
      Check(m.ok() && m.peak == r.peak, at + ": the stage model equals the recorded peak (" + std::to_string(m.peak) + " vs " + std::to_string(r.peak) + ")");
      // OLD: the peak stage is open_verification (no resource stage). NEW (2026-12-16 re-measure): the resource stage inside the verification.
      Check(m.stage == srv::OpenStage::resource_artifacts, at + ": the peak stage is the verification's resource stage (got " + srv::OpenStageName(m.stage) + ")");
      // C1 (the built-in tier) is below the measured peak exactly by the tier's growth: the band P5a-2's second check closes.
      srv::OpenStageInputs c1 = r.in;
      c1.measured_credential = c1.credential;
      c1.measured_authorization = c1.authorization;
      const auto lower = srv::ComputeOpenStagePeak(c1);
      Check(lower.ok() && lower.peak + (r.in.measured_credential - r.in.credential) == r.peak, at + ": C1 = the peak less the tier's growth");
      // (tier-only: these rows carry the capture AS RESERVED; the production C1 also takes the smallest capture, so its gap is larger: proof_r3_open_ceiling A.2)
      std::printf("STAGE_MODEL S=%u members=%d peak=%" PRIu64 " c1_tier_only=%" PRIu64 " tier_gap=%" PRIu64 "\n", r.s, r.members, m.peak, lower.peak,
                  r.peak - lower.peak);
    }
    // Each stage wins when its figure dominates (hand values), the first stage on a tie, and an overflow is its own error.
    srv::OpenStageInputs h{};
    h.owner = 1; h.source = 10; h.credential = 5; h.authorization = 1; h.stream = 0; h.measured_credential = 5; h.measured_authorization = 1;
    Check(srv::ComputeOpenStagePeak(h).stage == srv::OpenStage::runtime_open && srv::ComputeOpenStagePeak(h).peak == 1 + 20 + 6, "hand: runtime_open");
    h.stream = 20;
    Check(srv::ComputeOpenStagePeak(h).stage == srv::OpenStage::credential_tier && srv::ComputeOpenStagePeak(h).peak == 1 + 10 + 20 + 6, "hand: credential_tier");
    h.capture = 2; h.scan = 30;
    Check(srv::ComputeOpenStagePeak(h).stage == srv::OpenStage::catalog_read && srv::ComputeOpenStagePeak(h).peak == 17 + 2 + 30, "hand: catalog_read");
    h.metadata = 40;
    Check(srv::ComputeOpenStagePeak(h).stage == srv::OpenStage::catalog_metadata, "hand: catalog_metadata");
    h.verification = 50;
    Check(srv::ComputeOpenStagePeak(h).stage == srv::OpenStage::open_verification && srv::ComputeOpenStagePeak(h).peak == 17 + 2 + 50, "hand: verification");
    h.members = 60;
    Check(srv::ComputeOpenStagePeak(h).stage == srv::OpenStage::filespace_members && srv::ComputeOpenStagePeak(h).peak == 17 + 60, "hand: filespace_members");
    h.members = 52;  // base + members = 69 = base + capture + verification: the earlier stage keeps the peak
    Check(srv::ComputeOpenStagePeak(h).stage == srv::OpenStage::open_verification, "hand: a tie keeps the earlier stage");
    h.verification = UINT64_MAX - 5;
    Check(srv::ComputeOpenStagePeak(h).error == srv::OpenBudgetError::overflow, "hand: an overflowing held set is refused overflow");
    std::set<std::string> names;
    for (int st = 1; st <= 6; ++st) names.insert(srv::OpenStageName(static_cast<srv::OpenStage>(st)));
    Check(names.size() == 6, "the six stages have six distinct names");
  }
  if (failures) { std::printf("FS_OPEN_BUDGET RED failures=%d\n", failures); return 1; }
  std::printf("FS_OPEN_BUDGET GREEN pairs=%u\n", pairs);
  return 0;
}
