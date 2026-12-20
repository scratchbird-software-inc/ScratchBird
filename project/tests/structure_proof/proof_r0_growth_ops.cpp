// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R0_GROWTH_OPS (tests.md group B and the S4 port/mailbox seams; native growth step S4).
//
// The growth OPERATION (NativeFilespaceGrower) at page size S, on COPIES of a production-created database that are removed at the end, every case on a
// management thread through a ManagementPort (own descriptor), judged by the independent raw-byte oracle of native_growth_test_support.hpp:
//   B.1 grow by one provisional increment: totals, file length, map count (oracle formula), free count, index == oracle, reservation chunks, byte
//       accounting (bytes_added, file_bytes_before/after), every old byte but page zero's body (and the last old map's link unit when a map is appended) intact;
//   B.2 grow by less than a map (one page) inside the last map's coverage: NO map page is written at all (only page zero's 384-byte body changes);
//   B.3 grow to the last map's coverage end exactly (no map), then by one page (the first appended map at the first page of its range, linked);
//   B.4 grow across a map boundary in one growth (several appended maps, one link);
//   B.5 many growths in a row (varied sizes): after each the oracle, the index and the file length agree;
//   B.6 replay and conflict: an exact replay returns the stored outcome (no I/O, no change), a changed request is STORAGE.GROWTH.RETRY_CONFLICT, a
//       second growth while one runs is STORAGE.GROWTH.IN_PROGRESS (single-flight);
//   B.7 an unaccounted tail (longer file than page zero declares): ordinary open ACCEPTS it and reports it as a message vector; the next growth discards it
//       (new pages are zero, not the tail's bytes) and reports the discarded bytes;
//   B.8 reopen after growth: discovery, the production map reader, a fresh index built from the file equal the oracle; old bytes unchanged;
//   B.9 the management port: wrong-thread calls are typed refusals (never a termination), writes below the published extent are refused with no I/O unless
//       a publication unit was announced, a truncate below the published size is refused, and the port's descriptor is independent of the user device's mutex;
//   B.10 the mailbox (priority lane, coalescing, upgrade, bounded) and the GrowthRequestSink adapter: a refused user allocation posts an urgent request, a
//       system allocation that spends into the reserve posts one too (decision 5).
// Ends by asserting only the database file exists. Not a performance claim (standing rule M4).
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"
#include "native_allocation_map.hpp"
#include "native_database_open_discovery.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <set>
#include <thread>

#include <fcntl.h>
#include <unistd.h>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
namespace fs = std::filesystem;
using gr::u64;
using u32 = std::uint32_t;
using Clock = std::chrono::steady_clock;

u32 S = 0;

gr::OracleChain OracleOf(const fs::path& p) {
  gr::OracleChain bad;
  const auto z = gr::RawPageZero(p, S);
  if (!z) {
    bad.error = "page zero unreadable";
    return bad;
  }
  u64 root = 0;
  for (const auto& r : z->roots)
    if (r.kind == 3) root = r.page_number;
  return gr::OracleReadChain(p, S, root, z->total_pages);
}
gr::Bytes WholeFile(const fs::path& p) {
  gr::Bytes b(gr::FileLength(p), 0);
  (void)gr::PRead(p, 0, b, b.size());
  return b;
}
// Bytes of `before` that differ in `after`, except page zero's body and (when a map was appended) the 512-byte link unit of `last_map_page`.
u64 UnexpectedDiffs(const gr::Bytes& before, const gr::Bytes& after, u64 last_map_page, bool link, u64* first = nullptr) {
  u64 n = 0;
  for (u64 b = 0; b < before.size() && b < after.size(); ++b) {
    if (before[b] == after[b]) continue;
    if (b >= d::kFilespacePageZeroGrowthBodyOffset && b < d::kFilespacePageZeroGrowthBodyOffset + d::kFilespacePageZeroGrowthBodyBytes) continue;
    if (link && b >= last_map_page * S && b < last_map_page * S + 512) continue;
    if (!n && first) *first = b;
    ++n;
  }
  return n;
}
pg::GrowthOperationResult Grow(gr::GrowthRig& rig, u64 pages, const pg::GrowthPolicy& policy = {}) {
  pg::GrowthOperationRequest rq;
  rq.request_uuid = rig.ids.Next();
  rq.filespace_uuid = rig.file.zero.bootstrap.filespace_uuid;
  rq.mode = pg::GrowthMode::by_pages;
  rq.value = pages;
  return rig.grower->Grow(rq, policy);
}
void SameAsOracle(st::ProofFinding& f, const std::string& at, const pg::AllocationMapIndex& index, const gr::OracleChain& o) {
  const auto snap = index.Snapshot();
  f.Require(o.ok(), at + ": the oracle accepts the file: " + o.error);
  f.Require(index.free_count() == o.free_live && index.total_pages() == o.total && snap.size() == o.maps.size(), at + ": index free/total/maps equal the oracle's");
  for (std::size_t i = 0; i < snap.size() && i < o.maps.size(); ++i)
    f.Require(snap[i].page == o.maps[i].page && snap[i].first_page == o.maps[i].first_page && snap[i].free == o.maps[i].free_live, at + ": map " + std::to_string(i) + " equals the oracle's");
}

// One growth of `n` pages on an open rig, judged completely.
struct Judged {
  pg::GrowthOperationResult r;
  u64 maps_appended = 0;
};
Judged GrowAndJudge(st::ProofFinding& f, const std::string& at, gr::GrowthRig& rig, const fs::path& p, u64 n, const pg::GrowthPolicy& policy = {}) {
  Judged j;
  const auto before_oracle = OracleOf(p);
  const auto before_bytes = WholeFile(p);
  const u64 T0 = rig.file.zero.total_pages;  // refreshed below
  (void)T0;
  const auto zero0 = gr::RawPageZero(p, S);
  const u64 total0 = zero0 ? zero0->total_pages : 0;
  j.r = Grow(rig, n, policy);
  f.Require(j.r.ok(), at + ": the growth succeeds: " + pg::GrowthErrorCode(j.r.error));
  if (!j.r.ok()) return j;
  const u64 T1 = total0 + n;
  j.maps_appended = gr::OracleMapsToAppend(S, before_oracle.covered, T1);
  f.Require(j.r.committed && j.r.old_total_pages == total0 && j.r.new_total_pages == T1 && j.r.pages_added == n && j.r.bytes_added == n * S,
            at + ": old/new total and pages/bytes added in the result");
  f.Require(j.r.map_pages_added == j.maps_appended, at + ": map pages added == the oracle's count (" + std::to_string(j.r.map_pages_added) + " vs " + std::to_string(j.maps_appended) + ")");
  f.Require(gr::FileLength(p) == T1 * S && j.r.file_bytes_after == T1 * S && j.r.file_bytes_before >= total0 * S, at + ": file length == total * page size; result file bytes before/after");
  const auto o = OracleOf(p);
  f.Require(o.ok() && o.total == T1, at + ": the oracle accepts the grown file: " + o.error);
  f.Require(o.ok() && o.free_live == before_oracle.free_live + n - j.maps_appended, at + ": free pages grew by n minus the appended maps' own pages");
  {
    u64 other = 0;
    for (const auto& m : o.maps) other += m.other_live;
    f.Require(o.ok() && o.free_live + o.allocated_live + other == T1, at + ": free + allocated + other == total (byte accounting)");
  }
  SameAsOracle(f, at, rig.index, o);
  const auto after_bytes = WholeFile(p);
  u64 first = 0;
  const u64 bad = UnexpectedDiffs(before_bytes, after_bytes, before_oracle.maps.empty() ? 0 : before_oracle.maps.back().page, j.maps_appended > 0, &first);
  f.Require(bad == 0, at + ": every old byte survives but page zero's body" + std::string(j.maps_appended ? " and the last old map's link unit" : "") + " (" + std::to_string(bad) + " differ, first " + std::to_string(first) + ")");
  if (j.maps_appended > 0) {
    const u64 E0 = before_oracle.covered, C = gr::OracleSlotsPerPage(S);
    f.Require(o.ok() && o.maps.size() == before_oracle.maps.size() + j.maps_appended && o.maps[before_oracle.maps.size() - 1].next == E0, at + ": the last old map links to the first appended map");
    for (u64 k = 0; o.ok() && k < j.maps_appended && before_oracle.maps.size() + k < o.maps.size(); ++k)
      f.Require(o.maps[before_oracle.maps.size() + k].page == E0 + k * C && o.maps[before_oracle.maps.size() + k].first_page == E0 + k * C, at + ": appended map " + std::to_string(k) + " sits at the first page of its range");
  } else {
    f.Require(o.ok() && o.maps.size() == before_oracle.maps.size(), at + ": no map page was appended");
  }
  return j;
}

// A sink that sleeps in ExtendTo and reports entry (for the single-flight case).
class SlowExtendSink final : public d::CarefulWriteSink {
 public:
  SlowExtendSink(d::CarefulWriteSink& inner, std::chrono::milliseconds sleep) : inner_(inner), sleep_(sleep) {}
  d::BoundedIoResult WriteAt(u64 o, std::span<const scratchbird::core::platform::byte> b) override { return inner_.WriteAt(o, b); }
  d::BoundedIoResult ReadAt(u64 o, std::span<scratchbird::core::platform::byte> b) override { return inner_.ReadAt(o, b); }
  d::BoundedIoResult Sync() override { return inner_.Sync(); }
  bool forced_ordered() const noexcept override { return inner_.forced_ordered(); }
  d::CarefulExtendResult ExtendTo(u64 n, d::CarefulExtendReservation r) noexcept override {
    entered.store(true);
    std::this_thread::sleep_for(sleep_);
    return inner_.ExtendTo(n, r);
  }
  d::CarefulSizeResult ObserveSize() noexcept override { return inner_.ObserveSize(); }
  d::CarefulTruncateResult TruncateTo(u64 n) noexcept override { return inner_.TruncateTo(n); }
  std::atomic<bool> entered{false};

 private:
  d::CarefulWriteSink& inner_;
  std::chrono::milliseconds sleep_;
};

pg::PageAllocationRequest Request(gr::GrowthIds& ids, bool system) {
  pg::PageAllocationRequest r;
  r.page_type = gr::PickRegisteredPageType();
  r.owner_uuid = ids.Next();
  r.page_uuid = ids.Next();
  r.allocation_uuid = ids.Next();
  r.system_owned = system;
  return r;
}
}  // namespace

int main(int argc, char** argv) {
  S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r0_growth_ops page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r0_growth_ops");
  const u64 T0 = gr::SmallTotal(S);
  const auto created = fixture.Create(T0);
  if (!created.ok) {
    std::printf("B.0 FAIL create refused: %s %s\nPROOF_RED page_size=%u\n", created.code.c_str(), created.detail.c_str(), S);
    return 1;
  }
  std::vector<fs::path> copies;
  int copy_no = 0;
  const auto fresh_copy = [&] {
    const auto p = fixture.CopyDatabaseTo("ops_copy_" + std::to_string(++copy_no) + ".bin");
    copies.push_back(p);
    return p;
  };
  const auto base = OracleOf(fixture.database_path());
  const u64 E0 = base.covered, C = gr::OracleSlotsPerPage(S);
  const u64 increment = pg::GrowthIncrementPagesForBytes(S);

  {  // B.1
    st::ProofFinding f;
    f.Require(increment * S <= 10ull * 1024 * 1024 && (increment + 1) * S > 10ull * 1024 * 1024, "B.1 the increment is the page count closest to 10 MiB without exceeding it (" + std::to_string(increment) + ")");
    f.Require(pg::GrowthIncrementPagesForBytes(S, 10000000) * S <= 10000000 && (pg::GrowthIncrementPagesForBytes(S, 10000000) + 1) * S > 10000000, "B.1 the same rule for 10,000,000 bytes (a parameter, not a constant)");
    const auto p = fresh_copy();
    gr::GrowthRig rig(p);
    f.Require(rig.ok, "B.1 rig: " + rig.error);
    if (rig.ok) {
      pg::GrowthPolicy policy;
      const auto j = GrowAndJudge(f, "B.1", rig, p, increment, policy);
      const u64 chunk_pages = policy.io_chunk_bytes >= S ? policy.io_chunk_bytes / S : 1;
      f.Require(j.r.extend_chunks == (increment + chunk_pages - 1) / chunk_pages, "B.1 the extension ran in ceil(n / chunk) reservation chunks (" + std::to_string(j.r.extend_chunks) + ")");
      f.Require(j.r.tail_bytes_discarded == 0 && !j.r.tail_left && !j.r.replayed && !j.r.uncertain_effect, "B.1 no tail, no replay, no uncertainty");
    }
    rep.Report("B.1 grow by one increment", f);
  }
  {  // B.2 / B.3
    st::ProofFinding f;
    const auto p = fresh_copy();
    gr::GrowthRig rig(p);
    f.Require(rig.ok, "B.2 rig: " + rig.error);
    if (rig.ok) {
      if (E0 > T0 + 1) {
        const auto j = GrowAndJudge(f, "B.2 one page inside the last map's coverage", rig, p, 1);
        f.Require(j.maps_appended == 0 && j.r.map_pages_added == 0, "B.2 no map page appended");
      } else {
        f.Note("B.2 not applicable at this create total (the last map has no spare slot)");
      }
      const u64 now = rig.index.total_pages();
      if (E0 > now) {
        const auto j = GrowAndJudge(f, "B.3 to the coverage end exactly", rig, p, E0 - now);
        f.Require(j.maps_appended == 0, "B.3 growing to exactly the last map's coverage end appends no map");
        const auto o = OracleOf(p);
        f.Require(o.ok() && o.total == E0 && o.beyond_slots == 0, "B.3 no beyond-extent slot is left");
      }
      const auto j2 = GrowAndJudge(f, "B.3 one page past the coverage end", rig, p, 1);
      f.Require(j2.maps_appended == 1, "B.3 one page past the end appends exactly one map");
    }
    rep.Report("B.2/B.3 less than a map; to the last map exactly; one past it", f);
  }
  {  // B.4
    st::ProofFinding f;
    const auto p = fresh_copy();
    gr::GrowthRig rig(p);
    f.Require(rig.ok, "B.4 rig: " + rig.error);
    if (rig.ok) {
      // across the boundary: k appended maps, the last holding a single live slot (k = 3 where the files stay small, fewer at the big page sizes)
      u64 k = 3;
      while (k > 1 && ((E0 - T0) + (k - 1) * C + 1) * S > (256ull << 20)) --k;
      const u64 n = (E0 - T0) + (k - 1) * C + 1;
      const auto j = GrowAndJudge(f, "B.4 across a map boundary", rig, p, n);
      f.Require(j.maps_appended == k, "B.4 " + std::to_string(k) + " appended maps (" + std::to_string(j.maps_appended) + ")");
    }
    rep.Report("B.4 grow across a map boundary", f);
  }
  {  // B.5
    st::ProofFinding f;
    const auto p = fresh_copy();
    gr::GrowthRig rig(p);
    f.Require(rig.ok, "B.5 rig: " + rig.error);
    if (rig.ok) {
      const std::vector<u64> steps{1, C, C + 1, 3 * C - 2, 7, 2 * C, 1, C - 1};
      int k = 0;
      u64 total = rig.index.total_pages();
      for (const auto n : steps) {
        if ((total + n) * S > (256ull << 20)) continue;  // bounded file size at the big page sizes
        GrowAndJudge(f, "B.5 step " + std::to_string(++k) + " (+" + std::to_string(n) + ")", rig, p, n);
        total += n;
      }
      f.Require(k >= 3, "B.5 at least three growths ran (" + std::to_string(k) + ")");
    }
    rep.Report("B.5 many growths in a row", f);
  }
  {  // B.6 replay / conflict / single flight
    st::ProofFinding f;
    const auto p = fresh_copy();
    gr::GrowthRig rig(p);
    f.Require(rig.ok, "B.6 rig: " + rig.error);
    if (rig.ok) {
      pg::GrowthOperationRequest rq;
      rq.request_uuid = rig.ids.Next();
      rq.filespace_uuid = rig.file.zero.bootstrap.filespace_uuid;
      rq.value = 3;
      pg::GrowthPolicy policy;
      const auto first = rig.grower->Grow(rq, policy);
      f.Require(first.ok() && !first.replayed, "B.6 the first request grows");
      const auto digest = st::NativeProofFixture::DigestOf(p);
      const auto again = rig.grower->Grow(rq, policy);
      f.Require(again.ok() && again.replayed && again.new_total_pages == first.new_total_pages && again.map_pages_added == first.map_pages_added,
                "B.6 an exact replay returns the stored outcome (replayed, same totals)");
      f.Require(st::NativeProofFixture::DigestOf(p) == digest && rig.index.total_pages() == first.new_total_pages, "B.6 the replay did no I/O and changed nothing");
      auto changed = rq;
      changed.value = 4;
      const auto conflict = rig.grower->Grow(changed, policy);
      f.Require(conflict.error == pg::GrowthError::retry_conflict && std::string(pg::GrowthErrorCode(conflict.error)) == "STORAGE.GROWTH.RETRY_CONFLICT",
                "B.6 a changed request under the same UUID is STORAGE.GROWTH.RETRY_CONFLICT");
      auto to_total = rq;
      to_total.mode = pg::GrowthMode::to_total;
      f.Require(rig.grower->Grow(to_total, policy).error == pg::GrowthError::retry_conflict, "B.6 a changed MODE under the same UUID is a conflict too");
      f.Require(st::NativeProofFixture::DigestOf(p) == digest, "B.6 a conflict changes nothing");
      f.Require(rig.grower->ledger_size() == 1, "B.6 one stored outcome");
    }
    rig.Close();
    // single flight: no port (any thread may call); the first growth sleeps in its extension, the second is refused at once.
    const auto q = fresh_copy();
    gr::OpenFile file(q, true);
    f.Require(file.ok, "B.6 open for single flight");
    if (file.ok) {
      pg::AllocationMapIndex index;
      gr::GrowthIds ids;
      SlowExtendSink slow(*file.sink, std::chrono::milliseconds(400));
      pg::NativeFilespaceGrower grower(gr::MakeGrowthEnvironment(file, &slow, nullptr, &index, &ids));
      pg::GrowthOperationResult a, b;
      pg::GrowthOperationRequest ra, rb;
      ra.request_uuid = ids.Next();
      rb.request_uuid = ids.Next();
      ra.filespace_uuid = rb.filespace_uuid = file.zero.bootstrap.filespace_uuid;
      ra.value = rb.value = 2;
      std::thread t([&] { a = grower.Grow(ra, {}); });
      while (!slow.entered.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      const auto t0 = Clock::now();
      b = grower.Grow(rb, {});
      const auto refused_ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
      t.join();
      f.Require(b.error == pg::GrowthError::in_progress && std::string(pg::GrowthErrorCode(b.error)) == "STORAGE.GROWTH.IN_PROGRESS", "B.6 a second growth while one runs is STORAGE.GROWTH.IN_PROGRESS");
      f.Require(refused_ms < 100, "B.6 the refusal is immediate, it does not wait for the running growth (" + std::to_string(refused_ms) + " ms of a 400 ms extension)");
      f.Require(a.ok(), "B.6 the running growth completes");
      f.Require(grower.Grow(rb, {}).ok(), "B.6 after it completes the refused request is admitted");
    }
    file.Close();
    rep.Report("B.6 replay, conflict, single flight", f);
  }
  {  // B.7 tail
    st::ProofFinding f;
    const auto p = fresh_copy();
    const u64 tail_bytes = 3ull * S + 17;
    {
      gr::OpenFile raw(p, true);
      f.Require(raw.ok, "B.7 open to craft a tail");
      if (raw.ok) {
        f.Require(raw.sink->ExtendTo(T0 * S + tail_bytes, d::CarefulExtendReservation::require_native).ok(), "B.7 the tail is reserved");
        std::vector<scratchbird::core::platform::byte> junk(tail_bytes, 0xEE);
        f.Require(raw.sink->WriteAt(T0 * S, junk).ok() && raw.sink->Sync().ok(), "B.7 the tail holds junk");
      }
    }
    const auto digest = st::NativeProofFixture::DigestOf(p);
    const auto found = scratchbird::storage::database::DiscoverNativeDatabaseAtPath(p.string());
    f.Require(found.ok(), "B.7 ordinary open ACCEPTS a file longer than page zero declares: " + found.code + " " + found.detail);
    f.Require(found.extent.observed && found.extent.unaccounted_tail && found.extent.unaccounted_bytes == tail_bytes && found.extent.unaccounted_pages == 3 &&
                  found.extent.trailing_partial_bytes == 17 && found.extent.declared_bytes == T0 * S && found.extent.observed_bytes == T0 * S + tail_bytes,
              "B.7 the tail is reported as a message vector with exact values");
    f.Require(std::string(found.extent.code()) == "STORAGE.GROWTH.UNACCOUNTED_TAIL" && found.page_zero &&
                  found.extent.filespace_uuid == found.page_zero->bootstrap.filespace_uuid && found.extent.page_zero_uuid == found.page_zero->page_uuid,
              "B.7 the vector carries a stable code and the UUIDs of the filespace and page zero (no text)");
    f.Require(st::NativeProofFixture::DigestOf(p) == digest, "B.7 the open never writes (the file is byte-identical)");
    {
      d::FileDevice dev;
      f.Require(dev.Open(p.string(), d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok(), "B.7 read-only open");
      if (found.page_zero && dev.is_open()) {
        const auto chain = pg::ReadNativeAllocationChainFromOpenDevice(
            dev, {found.page_zero->bootstrap.database_uuid, found.page_zero->bootstrap.filespace_uuid, found.page_zero->bootstrap.page_size_profile_uuid}, 8 * T0 * S);
        f.Require(chain.ok(), "B.7 the production map reader accepts the file with a tail");
      }
      if (dev.is_open()) (void)dev.Close();
    }
    gr::GrowthRig rig(p);
    f.Require(rig.ok, "B.7 rig: " + rig.error);
    if (rig.ok) {
      const auto before_oracle = OracleOf(p);
      const u64 n = 2;  // less than the tail: the discard is still the whole tail
      const auto r = Grow(rig, n);
      f.Require(r.ok(), std::string("B.7 the growth succeeds over a tail: ") + pg::GrowthErrorCode(r.error));
      f.Require(r.tail_bytes_discarded == tail_bytes && !r.tail_left && gr::FileLength(p) == (T0 + n) * S, "B.7 the next growth discarded the tail (" + std::to_string(r.tail_bytes_discarded) + " bytes) and the file is exactly the new size");
      const auto bytes = WholeFile(p);
      u64 junk_left = 0;
      std::set<u64> maps;
      const auto o = OracleOf(p);
      for (const auto& m : o.maps) maps.insert(m.page);
      for (u64 page = T0; page < T0 + n; ++page)
        if (!maps.count(page))
          for (u64 b = page * S; b < (page + 1) * S; ++b) junk_left += bytes[b] != 0;
      f.Require(junk_left == 0, "B.7 the new pages are zero: none of the tail's bytes leaked into the new range");
      f.Require(o.ok() && o.free_live == before_oracle.free_live + n - gr::OracleMapsToAppend(S, before_oracle.covered, T0 + n), "B.7 the oracle accepts the grown file");
    }
    rig.Close();
    rep.Report("B.7 an unaccounted tail is accepted at open, reported, and discarded by the next growth", f);
  }
  {  // B.8 reopen
    st::ProofFinding f;
    const auto p = fresh_copy();
    u64 T1 = 0;
    gr::Bytes grown;
    {
      gr::GrowthRig rig(p);
      f.Require(rig.ok, "B.8 rig: " + rig.error);
      if (rig.ok) {
        const auto r = Grow(rig, increment);
        f.Require(r.ok(), "B.8 grow");
        T1 = r.new_total_pages;
      }
    }
    grown = WholeFile(p);
    const auto found = scratchbird::storage::database::DiscoverNativeDatabaseAtPath(p.string());
    f.Require(found.ok() && found.page_zero->total_pages == T1 && !found.extent.unaccounted_tail, "B.8 discovery accepts the grown file: total " + std::to_string(T1) + ", no tail");
    gr::OpenFile again(p, true);
    f.Require(again.ok, "B.8 reopen");
    if (again.ok) {
      pg::AllocationMapIndex fresh;
      f.Require(fresh.Build(*again.sink, again.binding) == pg::AllocationWriteError::none, "B.8 an index built from the reopened file");
      SameAsOracle(f, "B.8", fresh, OracleOf(p));
      f.Require(WholeFile(p) == grown, "B.8 the reopen and the Build changed no byte");
    }
    rep.Report("B.8 reopen after growth", f);
  }
  {  // B.9 port rules
    st::ProofFinding f;
    const auto p = fresh_copy();
    gr::GrowthRig rig(p);
    f.Require(rig.ok, "B.9 rig: " + rig.error);
    if (rig.ok) {
      auto& port = rig.port;
      const u64 published = port.published_total_pages() * S;
      f.Require(port.OnOwnerThread() && port.published_total_pages() == T0, "B.9 the port is bound to this thread and knows the published total");
      std::vector<scratchbird::core::platform::byte> buf(512, 0x11), copy(512);
      const auto digest = st::NativeProofFixture::DigestOf(p);
      auto refused = port.WriteAt(0, buf);
      f.Require(refused.error == d::BoundedIoError::port_range_refused && st::NativeProofFixture::DigestOf(p) == digest, "B.9 a write below the published extent is refused with no I/O");
      refused = port.WriteAt(published - 512, buf);
      f.Require(refused.error == d::BoundedIoError::port_range_refused, "B.9 the last published bytes are protected");
      f.Require(port.ReadAt(0, copy).ok() && port.ObserveSize().ok && port.ObserveSize().size_bytes == published, "B.9 reads are unrestricted");
      // a publication unit announced: the same bytes may be rewritten
      std::vector<scratchbird::core::platform::byte> unit(d::kFilespacePageZeroGrowthBodyBytes);
      f.Require(port.ReadAt(d::kFilespacePageZeroGrowthBodyOffset, unit).ok(), "B.9 read the page-zero body");
      f.Require(port.PermitPublicationWrite(d::kFilespacePageZeroGrowthBodyOffset, d::kFilespacePageZeroGrowthBodyBytes), "B.9 announce the page-zero publication unit");
      f.Require(port.WriteAt(d::kFilespacePageZeroGrowthBodyOffset, unit).ok(), "B.9 the announced unit may be written");
      f.Require(port.WriteAt(d::kFilespacePageZeroGrowthBodyOffset - 8, unit).error == d::BoundedIoError::port_range_refused, "B.9 a write that strays outside the announced unit is refused");
      port.ClearPublicationPermits();
      f.Require(port.WriteAt(d::kFilespacePageZeroGrowthBodyOffset, unit).error == d::BoundedIoError::port_range_refused, "B.9 once cleared the unit is protected again");
      f.Require(port.TruncateTo(published - S).error == d::CarefulTruncateError::port_below_published, "B.9 a truncate below the published size is refused");
      f.Require(port.refused_range() >= 4, "B.9 the refusals are counted (" + std::to_string(port.refused_range()) + ")");
      // wrong thread: typed refusals, never a termination
      d::BoundedIoResult w, r, s;
      d::CarefulExtendResult e;
      d::CarefulTruncateResult t;
      pg::GrowthOperationResult g;
      bool owner_seen = true;
      std::thread other([&] {
        owner_seen = port.OnOwnerThread();
        w = port.WriteAt(published, buf);
        r = port.ReadAt(0, copy);
        s = port.Sync();
        e = port.ExtendTo(published + S, d::CarefulExtendReservation::require_native);
        t = port.TruncateTo(published);
        pg::GrowthOperationRequest rq;
        rq.request_uuid = rig.ids.Next();
        rq.filespace_uuid = rig.file.zero.bootstrap.filespace_uuid;
        rq.value = 1;
        g = rig.grower->Grow(rq, {});
      });
      other.join();
      f.Require(!owner_seen && w.error == d::BoundedIoError::port_wrong_thread && r.error == d::BoundedIoError::port_wrong_thread && s.error == d::BoundedIoError::port_wrong_thread &&
                    e.error == d::CarefulExtendError::port_wrong_thread && t.error == d::CarefulTruncateError::port_wrong_thread && g.error == pg::GrowthError::wrong_thread &&
                    std::string(pg::GrowthErrorCode(g.error)) == "STORAGE.GROWTH.WRONG_THREAD",
                "B.9 every call from another thread is a typed refusal (write, read, sync, extend, truncate, grow): the process is alive");
      f.Require(port.refused_wrong_thread() >= 5 && gr::FileLength(p) == published, "B.9 wrong-thread calls are counted and changed nothing");
      // the port's descriptor and mutex are its own: hold the USER device's operation guard in another thread; the port still works at once.
      // OLD: the timed window began with the fresh copy's page cache still dirty, so the port's Sync() also paid for flushing the whole
      // copied file (the stored resource pack makes it tens of MB). NEW (owner ruling 2026-12-17): the copy is flushed to disk BEFORE the
      // timer starts (a separate descriptor, not the port), so the window measures only the engine's size + fsync + extend; bound unchanged.
      {
        const int flush_fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
        f.Require(flush_fd >= 0 && ::fsync(flush_fd) == 0, "B.9 the fresh copy is flushed to disk before the timed window");
        if (flush_fd >= 0) ::close(flush_fd);
      }
      std::atomic<bool> held{false}, release{false};
      std::thread holder([&] {
        const auto guard = rig.file.device.AcquireOperationGuard();
        held.store(true);
        while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      });
      while (!held.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      const auto t0 = Clock::now();
      const bool sized = port.ObserveSize().ok;
      const bool synced = port.Sync().ok();
      const auto ext = port.ExtendTo(published, d::CarefulExtendReservation::require_native);
      const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
      release.store(true);
      holder.join();
      f.Note("B.9 timed window (size + sync + extend) " + std::to_string(ms) + " ms (bound 200 ms)");  // reported for the 2026-12-17 ruling
      f.Require(sized && synced && ext.ok() && ms < 200, "B.9 the port's size/sync/extend complete while another thread holds the USER device's operation guard (" + std::to_string(ms) + " ms): its descriptor and mutex are its own");
      f.Require(&port.device() != &rig.file.device, "B.9 the port's device object is a different one");
    }
    rig.Close();
    rep.Report("B.9 the management port: thread affinity, write bound, independent descriptor", f);
  }
  {  // B.10 mailbox
    st::ProofFinding f;
    pg::GrowthMailbox box;
    gr::GrowthIds ids;
    const auto a = ids.Next(), b = ids.Next(), c = ids.Next();
    auto mk = [&](const scratchbird::core::platform::Uuid& fs, pg::GrowthLane lane) {
      pg::GrowthMailRequest m;
      m.filespace_uuid = fs;
      m.lane = lane;
      m.total_pages = 10;
      return m;
    };
    f.Require(box.Post(mk(a, pg::GrowthLane::normal)) == pg::GrowthMailbox::PostOutcome::queued, "B.10 a normal post is queued");
    f.Require(box.Post(mk(b, pg::GrowthLane::urgent)) == pg::GrowthMailbox::PostOutcome::queued, "B.10 an urgent post is queued");
    f.Require(box.Post(mk(c, pg::GrowthLane::normal)) == pg::GrowthMailbox::PostOutcome::queued, "B.10 another normal post");
    f.Require(box.Post(mk(a, pg::GrowthLane::normal)) == pg::GrowthMailbox::PostOutcome::coalesced && box.pending() == 3, "B.10 a second post for the same filespace coalesces (one outstanding request per filespace)");
    f.Require(box.Post(mk(c, pg::GrowthLane::urgent)) == pg::GrowthMailbox::PostOutcome::upgraded_to_urgent && box.pending() == 3, "B.10 a higher lane replaces a lower one");
    f.Require(box.Post(mk(b, pg::GrowthLane::normal)) == pg::GrowthMailbox::PostOutcome::coalesced, "B.10 a lower lane never downgrades an urgent request");
    pg::GrowthMailRequest m;
    std::vector<scratchbird::core::platform::Uuid> order;
    std::vector<pg::GrowthLane> lanes;
    while (box.TryTake(m)) {
      order.push_back(m.filespace_uuid);
      lanes.push_back(m.lane);
    }
    f.Require(order.size() == 3 && order[0] == b && order[1] == c && order[2] == a && lanes[0] == pg::GrowthLane::urgent && lanes[1] == pg::GrowthLane::urgent && lanes[2] == pg::GrowthLane::normal,
              "B.10 the urgent lane is taken first (first posted first inside a lane), then the normal lane");
    f.Require(!box.TryTake(m) && box.pending() == 0, "B.10 empty");
    for (std::size_t i = 0; i < pg::GrowthMailbox::kCapacity; ++i) (void)box.Post(mk(ids.Next(), pg::GrowthLane::normal));
    f.Require(box.Post(mk(ids.Next(), pg::GrowthLane::urgent)) == pg::GrowthMailbox::PostOutcome::full && box.refused_full() == 1, "B.10 a full mailbox refuses (counted) instead of blocking");
    {  // WaitTake: times out on an empty box, and a post from another thread wakes it
      pg::GrowthMailbox quiet;
      pg::GrowthMailRequest none;
      const auto w0 = Clock::now();
      const bool timed_out = !quiet.WaitTake(none, std::chrono::milliseconds(60));
      const double waited = std::chrono::duration<double, std::milli>(Clock::now() - w0).count();
      f.Require(timed_out && waited >= 50, "B.10 WaitTake on an empty mailbox times out (" + std::to_string(waited) + " ms of 60)");
      std::thread poster([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        (void)quiet.Post(mk(ids.Next(), pg::GrowthLane::urgent));
      });
      const auto w1 = Clock::now();
      const bool woke = quiet.WaitTake(none, std::chrono::milliseconds(5000));
      const double woke_ms = std::chrono::duration<double, std::milli>(Clock::now() - w1).count();
      poster.join();
      f.Require(woke && none.lane == pg::GrowthLane::urgent && woke_ms < 2000, "B.10 a post from another thread wakes the waiting management thread (" + std::to_string(woke_ms) + " ms)");
    }
    // the adapter on a real index
    const auto p = fresh_copy();
    gr::OpenFile file(p, true);
    f.Require(file.ok, "B.10 open");
    if (file.ok) {
      pg::GrowthMailbox mailbox;
      pg::GrowthMailboxSink sink(mailbox, file.zero.bootstrap.filespace_uuid);
      pg::AllocationMapIndex index;
      index.SetGrowthRequestSink(&sink);
      auto binding = file.binding;
      binding.index = &index;
      f.Require(index.Build(*file.sink, binding) == pg::AllocationWriteError::none, "B.10 Build");
      const u64 free = index.free_count();
      index.SetReservePages(free - 1);
      gr::GrowthIds pids;
      const auto ok1 = pg::AllocatePage(*file.sink, binding, Request(pids, false));
      f.Require(ok1.ok() && mailbox.pending() == 0, "B.10 a user allocation above the reserve posts nothing");
      const auto refused = pg::AllocatePage(*file.sink, binding, Request(pids, false));
      f.Require(refused.error == pg::AllocationWriteError::reserve_reached && mailbox.pending() == 1, "B.10 a refused user allocation posts a request");
      pg::GrowthMailRequest got;
      f.Require(mailbox.TryTake(got) && got.lane == pg::GrowthLane::urgent && got.reason == pg::GrowthReason::allocation_refused && got.filespace_uuid == file.zero.bootstrap.filespace_uuid &&
                    got.total_pages == T0 && got.reserve_pages == free - 1,
                "B.10 it is on the urgent lane with the filespace UUID, total and reserve (allocation_refused)");
      const auto sys = pg::AllocatePage(*file.sink, binding, Request(pids, true));
      f.Require(sys.ok(), "B.10 a system-owned (chain-growth) allocation may use the reserve");
      f.Require(mailbox.TryTake(got) && got.lane == pg::GrowthLane::urgent && got.reason == pg::GrowthReason::reserve_used && got.free_pages <= got.reserve_pages,
                "B.10 and it ALSO posts the growth request once it has spent into the reserve (reserve_used, decision 5)");
    }
    file.Close();
    rep.Report("B.10 the growth mailbox and the request-sink adapter", f);
  }
  for (const auto& c2 : copies) {
    std::error_code ec;
    fs::remove(c2, ec);
  }
  return rep.Finish("r0_growth_ops", S, fixture);
}
