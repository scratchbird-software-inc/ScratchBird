// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R0_GROWTH_MAP_ARITH (tests.md group A1/A4-prefix; growth step S2; owner Q2 = map format v2).
//
// The coverage arithmetic of the full-coverage (version 2) allocation map at page size S, and the production create's maps against it:
//   A1.1 C recomputed: the engine's AllocationMapInplaceSlotsPerPage(S) equals the oracle's own recomputation from the page layout rule
//        (largest N with roundup128(512 + ceil(N/2)) + 128 N <= S); the design table value is a NOTE, not the expectation.
//   A1.2 boundaries: for totals T in {1, C-1, C, C+1, 2C-1, 2C, 2C+1, 5C-1, 5C, 5C+1, 1009*C+7}: maps = ceil(T/C), the last map's first page,
//        coverage end E0 = maps*C >= T, beyond-extent slots E0-T < C, page T-1 inside the last map; version 1 rule (short last map) coverage end = T.
//   A1.3 growth arithmetic: for (T0, n) pairs, m = ceil((T1-E0)/C) when T1 > E0 else 0; the appended map j sits at E0 + j*C; free after = n - m (case B)
//        or n (case A); u64 checked multiplication of T*S refused at the u64 and platform-extent limits (arithmetic only, no I/O).
//   A1.4 the PRODUCTION create at S (T not a multiple of C): every map is version 2 with C slots (the last one covers beyond-extent slots, free and
//        recordless), maps = ceil(T/C), every map's format total = T, the chain bounded by page zero accepted by the independent oracle; the oracle's
//        free count equals page zero's free_pages and equals the production walker's count; where cheap, an exact-multiple T has NO beyond-extent slot.
// Independent oracles: the layout is read from raw bytes by OracleReadChain; counts are the test's own. Ends by asserting only the database file exists.
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"
#include "native_database_open_discovery.hpp"

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
using gr::u64;
}  // namespace

int main(int argc, char** argv) {
  const std::uint32_t S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r0_growth_map_arith page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r0_growth_map_arith");
  const u64 C = gr::OracleSlotsPerPage(S);

  {  // A1.1
    st::ProofFinding f;
    f.Require(C > 0, "the oracle finds a positive coverage");
    f.Require(pg::AllocationMapInplaceSlotsPerPage(S) == C,
              "AllocationMapInplaceSlotsPerPage(" + std::to_string(S) + ")=" + std::to_string(pg::AllocationMapInplaceSlotsPerPage(S)) + " equals the oracle's " + std::to_string(C));
    // The N+1 slot count must NOT fit (maximality), recomputed here.
    const auto roundup = [](u64 n) { return (n + 127) / 128 * 128; };
    f.Require(roundup(512 + (C + 1) / 2) + 128 * C <= S, "C slots fit");
    f.Require(roundup(512 + (C + 2) / 2) + 128 * (C + 1) > S, "C+1 slots do not fit");
    const std::array<std::pair<std::uint32_t, u64>, 6> table{{{4096, 27}, {8192, 59}, {16384, 123}, {32768, 251}, {65536, 506}, {131072, 1016}}};
    for (const auto& [size, expected] : table)
      if (size == S) f.Note("design table says C=" + std::to_string(expected) + ", recomputed C=" + std::to_string(C) + (expected == C ? " (equal)" : " (DIFFERENT)"));
    rep.Report("A1.1 coverage recomputed from the layout rule", f);
  }
  {  // A1.2
    st::ProofFinding f;
    const std::array<u64, 11> totals{1, C - 1, C, C + 1, 2 * C - 1, 2 * C, 2 * C + 1, 5 * C - 1, 5 * C, 5 * C + 1, 1009 * C + 7};
    for (const u64 T : totals) {
      if (T == 0) continue;
      const u64 maps = (T + C - 1) / C, last_first = (T - 1) / C * C, E0 = maps * C, beyond = E0 - T;
      const std::string at = " at T=" + std::to_string(T);
      f.Require(maps >= 1 && maps * C >= T && (maps - 1) * C < T, "maps = ceil(T/C)" + at);
      f.Require(E0 >= T && beyond < C, "coverage end >= T and the beyond-extent slots are fewer than a map" + at);
      f.Require(last_first <= T - 1 && T - 1 < last_first + C, "page T-1 lies in the last map" + at);
      f.Require(last_first == (maps - 1) * C, "the last map's first page" + at);
      // version 1 (short last map): coverage end = T, the last map has T - first slots.
      const u64 v1_last_slots = T - last_first;
      f.Require(v1_last_slots >= 1 && v1_last_slots <= C, "version-1 last map slots in 1..C" + at);
      f.Require((maps - 1) * C + v1_last_slots == T, "version-1 coverage end equals T" + at);
    }
    rep.Report("A1.2 coverage boundaries (off-by-one at the last page of a map)", f);
  }
  {  // A1.3
    st::ProofFinding f;
    struct Case { u64 T0, n; };
    const std::array<Case, 8> cases{{{C - 3, 2}, {C - 3, 3}, {C - 3, 4}, {C, 1}, {C, C}, {C, C + 1}, {2 * C + 5, 3 * C}, {7, 10 * C + 3}}};
    for (const auto& c : cases) {
      const u64 T1 = c.T0 + c.n, E0 = (c.T0 + C - 1) / C * C;
      const u64 m = T1 > E0 ? (T1 - E0 + C - 1) / C : 0;
      const u64 end = E0 + m * C;
      const std::string at = " at T0=" + std::to_string(c.T0) + " n=" + std::to_string(c.n);
      f.Require(end >= T1, "coverage after growth reaches the new total" + at);
      f.Require(m == 0 ? T1 <= E0 : (T1 - E0 + C - 1) / C == m && end - T1 < C, "m is the least number of maps that cover the new total" + at);
      for (u64 j = 0; j < m; ++j) f.Require((E0 + j * C) % C == 0 && E0 + j * C < T1, "appended map " + std::to_string(j) + " sits at the first page of its range, inside the new total" + at);
      const u64 free_after = m ? c.n - m : c.n;  // each appended map allocates its own page
      f.Require(free_after + m == c.n, "free after growth = n - m (case B) or n (case A)" + at);
    }
    // u64 checked arithmetic: T * S must not overflow; the platform extent limit is half of u64.
    const u64 limit_u64 = UINT64_MAX / S, limit_platform = static_cast<u64>(INT64_MAX) / S;
    u64 product = 0;
    f.Require(!__builtin_mul_overflow(limit_u64, static_cast<u64>(S), &product) && __builtin_mul_overflow(limit_u64 + 1, static_cast<u64>(S), &product),
              "floor(2^64/S) pages fit in u64 bytes and one more overflows");
    f.Require(d::CheckFileDeviceExtent(limit_platform * S, 0).ok(), "the platform accepts floor((2^63-1)/S) pages");
    f.Require(!d::CheckFileDeviceExtent((limit_platform + 1) * S, 0).ok(), "the platform refuses floor((2^63-1)/S)+1 pages");
    rep.Report("A1.3 growth arithmetic and overflow limits", f);
  }
  {  // A1.4
    st::ProofFinding f;
    const u64 T = gr::SmallTotal(S);
    const auto created = fixture.Create(T);
    f.Require(created.ok, "the production create at T=" + std::to_string(T) + ": " + created.code + " " + created.detail);
    if (created.ok) {
      gr::OpenFile file(fixture.database_path(), false);
      f.Require(file.ok, "the file opens read-only (" + file.error + ")");
      if (file.ok) {
        const auto oracle = gr::OracleReadChain(fixture.database_path(), S, file.allocation_root.page_number, file.zero.total_pages);
        f.Require(oracle.ok(), "the independent oracle accepts the created chain: " + oracle.error);
        f.Require(file.zero.total_pages == T, "page zero total is the requested total");
        f.Require(T % C != 0, "this proof's total is not a multiple of C (has beyond-extent slots)");
        const u64 maps = (T + C - 1) / C;
        f.Require(oracle.maps.size() == maps, "map count = ceil(T/C): oracle " + std::to_string(oracle.maps.size()) + ", expected " + std::to_string(maps));
        for (const auto& m : oracle.maps) {
          f.Require(m.version == 2, "map " + std::to_string(m.sequence) + " is family version 2");
          f.Require(m.slots == C, "map " + std::to_string(m.sequence) + " has full coverage");
          f.Require(m.format_total == T, "map " + std::to_string(m.sequence) + " format total equals the create total");
        }
        f.Require(oracle.beyond_slots == maps * C - T, "beyond-extent slots = maps*C - T (" + std::to_string(oracle.beyond_slots) + ")");
        f.Require(oracle.covered == maps * C, "coverage end = maps*C");
        f.Require(oracle.free_live == file.zero.free_pages, "oracle free count " + std::to_string(oracle.free_live) + " equals page zero's free_pages " + std::to_string(file.zero.free_pages));
        const auto walked = pg::AllocationMapChain::Load(*file.sink, file.binding);
        f.Require(walked.ok(), "the production walker accepts the chain");
        if (walked.ok()) {
          f.Require(walked.chain->free_slots() == oracle.free_live, "walker free count equals the oracle's");
          f.Require(walked.chain->total_pages() == T, "the walker's total is page zero's");
        }
        const auto read = pg::ReadNativeAllocationChainFromOpenDevice(file.device, file.bootstrap(), 64ull << 20);
        f.Require(read.ok(), "the open-path reader accepts the chain");
        if (read.ok()) {
          f.Require(read.state_counts[0] == oracle.free_live, "open-path free popcount equals the oracle's (beyond-extent slots excluded)");
          f.Require(read.state_counts[2] == oracle.allocated_live, "open-path allocated popcount equals the oracle's");
          f.Require(read.state_counts[0] + read.state_counts[1] + read.state_counts[2] + read.state_counts[3] + read.state_counts[4] +
                            read.state_counts[5] + read.state_counts[6] + read.state_counts[7] == T,
                    "the state counts add up to page zero's total");
        }
        f.Note("T=" + std::to_string(T) + " C=" + std::to_string(C) + " maps=" + std::to_string(maps) + " beyond=" + std::to_string(oracle.beyond_slots) +
               " free=" + std::to_string(oracle.free_live));
      }
    }
    rep.Report("A1.4 the production create writes full-coverage version-2 maps", f);
  }
  {  // A1.5 exact multiple (cheap sizes only)
    st::ProofFinding f;
    const u64 T = gr::ExactMultipleTotal(S);
    if (!T) {
      f.Note("exact-multiple create skipped at this size by cost (C*S > 8 MiB); the arithmetic of A1.2 covers T = k*C");
    } else {
      st::NativeProofFixture exact(S, "r0_growth_map_arith_exact");
      const auto created = exact.Create(T);
      f.Require(created.ok, "create at T=k*C=" + std::to_string(T) + ": " + created.code + " " + created.detail);
      if (created.ok) {
        gr::OpenFile file(exact.database_path(), false);
        f.Require(file.ok, "open");
        if (file.ok) {
          const auto oracle = gr::OracleReadChain(exact.database_path(), S, file.allocation_root.page_number, file.zero.total_pages);
          f.Require(oracle.ok(), "oracle accepts: " + oracle.error);
          f.Require(oracle.beyond_slots == 0 && oracle.covered == T, "an exact-multiple total has no beyond-extent slot");
          f.Require(oracle.maps.size() == T / C, "maps = T/C");
        }
      }
      f.Merge(exact.AssertSingleFile());
    }
    rep.Report("A1.5 exact multiple has no beyond-extent slot", f);
  }
  return rep.Finish("r0_growth_map_arith", S, fixture);
}
