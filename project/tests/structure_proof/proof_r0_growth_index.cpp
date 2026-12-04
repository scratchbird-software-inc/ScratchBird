// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R0_GROWTH_INDEX (tests.md B7/B9/A4-prefix and the S3 allocation-index tests; growth step S3).
//
// The in-memory AllocationMapIndex at page size S, against a production-created database (copies, removed at the end):
//   X.1 Build: total, free count and per-map free counts equal the independent oracle (raw bytes bounded by page zero's total); beyond-extent slots
//       are not counted; page zero's free_pages field is a NON-authoritative hint (a copy with a corrupted hint builds the same index).
//   X.2 allocation through the index hands out distinct pages inside the total, each free in the oracle before, and keeps index and oracle equal.
//   X.3 I/O bound: an allocation through the index reads exactly ONE map page; without it the chain is walked (reads = chain length); both counted.
//   X.4 reserve and exhaustion: a user-owned allocation is refused (reserve_reached) at free <= reserve with NO write and a growth request posted; a
//       system-owned one may use the reserve; with nothing left filespace_full, no write, a posted request; the free-count observer sees every change;
//       no page at or beyond the total is ever returned and none twice.
//   X.5 reopen: a freshly built index equals the one maintained incrementally.
//   X.6 stale cache: out-of-band allocations make the index disagree with the page: the next allocation reports index_inconsistent with no write;
//       Reset + Build re-derives it from the file.
//   X.7 threads: four allocator threads plus a growth thread (hand-written extend/maps/link/page-zero commit/PublishGrowth, test code for S4's
//       operation) and a reader thread polling the atomic counts: all pages distinct and inside the total, the final index equals the oracle and page zero.
//   X.8 Build refuses a broken chain and stays unbuilt.
// Ends by asserting only the database file exists. Not a performance claim (standing rule M4).
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"
#include "../support/careful_write_crash_sink.hpp"

#include <atomic>
#include <numeric>
#include <filesystem>
#include <set>
#include <thread>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
namespace fs = std::filesystem;
using gr::u64;
using u32 = std::uint32_t;
using AW = pg::AllocationWriteError;

// Counts reads (by size) and writes; passes everything through.
class CountingSink final : public d::CarefulWriteSink {
 public:
  explicit CountingSink(d::CarefulWriteSink& inner) : inner_(inner) {}
  d::BoundedIoResult WriteAt(u64 o, std::span<const scratchbird::core::platform::byte> b) override {
    ++writes;
    return inner_.WriteAt(o, b);
  }
  d::BoundedIoResult ReadAt(u64 o, std::span<scratchbird::core::platform::byte> b) override {
    ++reads;
    if (b.size() == page) ++page_reads;
    else if (b.size() > page) ++larger_reads;
    return inner_.ReadAt(o, b);
  }
  d::BoundedIoResult Sync() override { return inner_.Sync(); }
  bool forced_ordered() const noexcept override { return inner_.forced_ordered(); }
  u64 reads = 0, page_reads = 0, larger_reads = 0, writes = 0;
  u64 page = 0;

 private:
  d::CarefulWriteSink& inner_;
};
struct MockGrowth final : pg::GrowthRequestSink, pg::FreeCountObserver {
  std::atomic<u64> posts{0}, last_free{~0ull}, observed{0};
  u64 last_total = 0, last_reserve = 0;
  bool last_urgent = false;
  void PostGrowthRequest(const pg::GrowthRequest& r) noexcept override {
    ++posts;
    last_total = r.total_pages;
    last_reserve = r.reserve_pages;
    last_urgent = r.urgent;
  }
  void FreeCountChanged(u64 free, u64) noexcept override {
    last_free = free;
    ++observed;
  }
};

pg::PageAllocationRequest Request(gr::IdSource& ids, bool system) {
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
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r0_growth_index page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r0_growth_index");
  const u64 T = gr::TwoMapTotal(S);
  const auto created = fixture.Create(T);
  if (!created.ok) {
    std::printf("X.0 FAIL create refused: %s %s\nPROOF_RED page_size=%u\n", created.code.c_str(), created.detail.c_str(), S);
    return 1;
  }
  std::vector<fs::path> copies;
  int copy_no = 0;
  const auto fresh_copy = [&] {
    const auto p = fixture.CopyDatabaseTo("index_copy_" + std::to_string(++copy_no) + ".bin");
    copies.push_back(p);
    return p;
  };
  gr::IdSource ids;
  const auto oracle_of = [&](const fs::path& p, const gr::OpenFile& file) {
    return gr::OracleReadChain(p, S, file.allocation_root.page_number, file.zero.total_pages);
  };
  const auto same_as_oracle = [&](st::ProofFinding& f, const std::string& at, const pg::AllocationMapIndex& index, const gr::OracleChain& o) {
    const auto snap = index.Snapshot();
    f.Require(o.ok(), at + ": the oracle accepts the file: " + o.error);
    f.Require(index.free_count() == o.free_live, at + ": index free " + std::to_string(index.free_count()) + " == oracle free " + std::to_string(o.free_live));
    f.Require(index.total_pages() == o.total, at + ": index total == page zero total");
    f.Require(snap.size() == o.maps.size() && index.map_count() == o.maps.size(), at + ": map count equal");
    u64 sum = 0;
    for (std::size_t i = 0; i < snap.size() && i < o.maps.size(); ++i) {
      f.Require(snap[i].page == o.maps[i].page && snap[i].first_page == o.maps[i].first_page && snap[i].slots == o.maps[i].slots && snap[i].free == o.maps[i].free_live,
                at + ": map " + std::to_string(i) + " entry equals the oracle's");
      sum += snap[i].free;
    }
    f.Require(sum == index.free_count(), at + ": the per-map counts add up to the free count");
  };

  {  // X.1 build and hint
    st::ProofFinding f;
    const auto p = fresh_copy();
    gr::OpenFile file(p, true);
    f.Require(file.ok, "X.1 open: " + file.error);
    if (file.ok) {
      pg::AllocationMapIndex index;
      f.Require(!index.built(), "X.1 a new index is unbuilt");
      f.Require(index.Build(*file.sink, file.binding) == AW::none && index.built(), "X.1 Build succeeds");
      const auto o = oracle_of(p, file);
      same_as_oracle(f, "X.1", index, o);
      f.Require(index.free_count() == file.zero.free_pages, "X.1 at create the hint equals the true free count (" + std::to_string(file.zero.free_pages) + ")");
      f.Require(o.beyond_slots > 0, "X.1 the file has beyond-extent slots, and they are not counted");
      // the hint is non-authoritative: corrupt it in another copy
      const auto q = fresh_copy();
      gr::OpenFile other(q, true);
      f.Require(other.ok, "X.1 hint copy opens");
      if (other.ok) {
        auto changed = other.zero;
        changed.free_pages = 1;
        const auto enc = d::EncodeFilespacePageZero(changed);
        f.Require(enc.ok(), "X.1 a page zero with a wrong free hint encodes");
        if (enc.ok()) {
          f.Require(other.sink->WriteAt(0, *enc.bytes).ok() && other.sink->Sync().ok(), "X.1 the wrong hint is written");
          other.Close();
          gr::OpenFile again(q, true);
          f.Require(again.ok && again.zero.free_pages == 1, "X.1 the file still opens with a hint that is wrong");
          if (again.ok) {
            pg::AllocationMapIndex index2;
            f.Require(index2.Build(*again.sink, again.binding) == AW::none && index2.free_count() == o.free_live && index2.free_count() != 1,
                      "X.1 the index is built from the map states, not from page zero's hint");
          }
        }
      }
    }
    rep.Report("X.1 Build equals the oracle; page zero's free_pages is a hint only", f);
  }
  {  // X.2 / X.3
    st::ProofFinding f;
    const auto p = fresh_copy();
    gr::OpenFile file(p, true);
    f.Require(file.ok, "X.2 open");
    if (file.ok) {
      pg::AllocationMapIndex index;
      auto binding = file.binding;
      binding.index = &index;
      f.Require(index.Build(*file.sink, binding) == AW::none, "X.2 Build");
      const auto before = oracle_of(p, file);
      const u64 chain = before.maps.size();
      const u64 K = 40;
      CountingSink counting(*file.sink);
      counting.page = S;
      std::set<u64> pages;
      u64 last = 0;
      for (u64 i = 0; i < K; ++i) {
        const auto r = pg::AllocatePage(counting, binding, Request(ids, false));
        f.Require(r.ok(), "X.2 allocation " + std::to_string(i) + " succeeds (" + pg::AllocationWriteErrorName(r.error) + ")");
        if (!r.ok()) break;
        f.Require(r.page_number < file.zero.total_pages, "X.2 the page lies inside the total");
        f.Require(pages.insert(r.page_number).second, "X.2 no page is handed out twice");
        f.Require(r.page_number > last || i == 0, "X.2 pages ascend (lowest free slot first)");
        last = r.page_number;
      }
      const auto after = oracle_of(p, file);
      f.Require(after.ok() && after.free_live == before.free_live - pages.size(), "X.2 the oracle's free count fell by exactly the allocations");
      same_as_oracle(f, "X.2 after allocations", index, after);
      // X.3: reads per allocation
      f.Require(counting.larger_reads == 0, "X.3 the index path never reads more than one page at a time");
      const double per = static_cast<double>(counting.page_reads) / static_cast<double>(pages.size() ? pages.size() : 1);
      f.Require(counting.page_reads == pages.size(), "X.3 the index path reads exactly ONE map page per allocation (" + std::to_string(counting.page_reads) + " page reads for " + std::to_string(pages.size()) + " allocations)");
      // the stand-alone path (no index) for comparison, on the same file
      CountingSink plain(*file.sink);
      plain.page = S;
      auto no_index = file.binding;  // index null: OLD behaviour (the whole chain is walked)
      const u64 J = 10;
      for (u64 i = 0; i < J; ++i) (void)pg::AllocatePage(plain, no_index, Request(ids, false));
      f.Require(plain.page_reads >= J * chain, "X.3 without an index every allocation walks the chain: " + std::to_string(plain.page_reads) + " page reads for " + std::to_string(J) + " allocations, chain of " + std::to_string(chain) + " maps");
      f.Require(chain < 2 || counting.page_reads / std::max<u64>(1, pages.size()) < plain.page_reads / J, "X.3 the index path reads fewer pages per allocation than the walk when the chain has several maps");
      f.Note("X.3 index: " + std::to_string(per) + " map-page reads per allocation (" + std::to_string(counting.reads) + " reads incl. 512-byte preimage reads); without index: " +
             std::to_string(static_cast<double>(plain.page_reads) / J) + " map-page reads per allocation over a chain of " + std::to_string(chain) + " maps");
      // the index was out of date after the stand-alone allocations (they bypass it): this is X.6's subject; rebuild to leave a clean state
      index.Reset();
      f.Require(index.Build(*file.sink, binding) == AW::none, "X.2 rebuild after bypassing allocations");
      same_as_oracle(f, "X.2 rebuilt", index, oracle_of(p, file));
    }
    rep.Report("X.2/X.3 allocation through the index; one map page per allocation", f);
  }
  {  // X.4 reserve and exhaustion; X.5 reopen
    st::ProofFinding f;
    const auto p = fresh_copy();
    gr::OpenFile file(p, true);
    f.Require(file.ok, "X.4 open");
    if (file.ok) {
      pg::AllocationMapIndex index;
      MockGrowth mock;
      index.SetGrowthRequestSink(&mock);
      index.SetFreeCountObserver(&mock);
      const u64 reserve = 5;
      index.SetReservePages(reserve);
      auto binding = file.binding;
      binding.index = &index;
      f.Require(index.Build(*file.sink, binding) == AW::none, "X.4 Build");
      const u64 initial = index.free_count();
      CountingSink counting(*file.sink);
      counting.page = S;
      std::set<u64> pages;
      u64 user_allocs = 0;
      AW refusal = AW::none;
      for (;;) {
        const auto r = pg::AllocatePage(counting, binding, Request(ids, false));
        if (!r.ok()) {
          refusal = r.error;
          break;
        }
        ++user_allocs;
        f.Require(r.page_number < file.zero.total_pages && pages.insert(r.page_number).second, "X.4 a user page inside the total and unique");
      }
      f.Require(refusal == AW::reserve_reached, std::string("X.4 the user is refused with reserve_reached (got ") + pg::AllocationWriteErrorName(refusal) + ")");
      f.Require(user_allocs == initial - reserve && index.free_count() == reserve, "X.4 users stopped with exactly the reserve left (" + std::to_string(index.free_count()) + ")");
      const u64 writes_before = counting.writes;
      const u64 posts_before = mock.posts.load();
      const auto again = pg::AllocatePage(counting, binding, Request(ids, false));
      f.Require(again.error == AW::reserve_reached && counting.writes == writes_before, "X.4 a refused allocation issues NO write");
      f.Require(mock.posts.load() == posts_before + 1 && mock.last_urgent && mock.last_total == file.zero.total_pages && mock.last_reserve == reserve,
                "X.4 every refusal posts one urgent growth request carrying total and reserve (never waits)");
      u64 system_allocs = 0;
      AW end = AW::none;
      for (;;) {
        const auto r = pg::AllocatePage(counting, binding, Request(ids, true));
        if (!r.ok()) {
          end = r.error;
          break;
        }
        ++system_allocs;
        f.Require(r.page_number < file.zero.total_pages && pages.insert(r.page_number).second, "X.4 a system page inside the total and unique");
      }
      f.Require(system_allocs == reserve && end == AW::filespace_full && index.free_count() == 0, "X.4 the system may use the reserve; with nothing left: filespace_full");
      const u64 w2 = counting.writes;
      f.Require(pg::AllocatePage(counting, binding, Request(ids, true)).error == AW::filespace_full && counting.writes == w2, "X.4 exhaustion issues NO write");
      f.Require(mock.last_free.load() == 0 && mock.observed.load() >= user_allocs + system_allocs, "X.4 the free-count observer saw every change and the last value");
      const auto o = oracle_of(p, file);
      f.Require(o.ok() && o.free_live == 0, "X.4 the oracle agrees that nothing is free");
      f.Require(pages.size() == initial && *pages.rbegin() < file.zero.total_pages, "X.4 every free page was handed out once; none at or beyond the total");
      same_as_oracle(f, "X.4", index, o);
      // X.5 reopen: a freshly built index equals the maintained one
      file.Close();
      gr::OpenFile reopened(p, true);
      f.Require(reopened.ok, "X.5 reopen");
      if (reopened.ok) {
        pg::AllocationMapIndex fresh;
        f.Require(fresh.Build(*reopened.sink, reopened.binding) == AW::none, "X.5 Build after reopen");
        const auto a = fresh.Snapshot(), b = index.Snapshot();
        bool equal = a.size() == b.size() && fresh.free_count() == index.free_count() && fresh.total_pages() == index.total_pages();
        for (std::size_t i = 0; equal && i < a.size(); ++i) equal = a[i].page == b[i].page && a[i].free == b[i].free && a[i].first_page == b[i].first_page;
        f.Require(equal, "X.5 the index built at reopen equals the one maintained by the allocations");
      }
    }
    rep.Report("X.4/X.5 reserve, exhaustion, refusals without writes, reopen equality", f);
  }
  {  // X.6 stale cache
    st::ProofFinding f;
    const auto p = fresh_copy();
    gr::OpenFile file(p, true);
    f.Require(file.ok, "X.6 open");
    if (file.ok) {
      pg::AllocationMapIndex index;
      auto binding = file.binding;
      binding.index = &index;
      f.Require(index.Build(*file.sink, binding) == AW::none, "X.6 Build");
      const auto snap = index.Snapshot();
      std::size_t first = 0;
      while (first < snap.size() && !snap[first].free) ++first;
      f.Require(first < snap.size(), "X.6 a map with free slots exists");
      if (first < snap.size()) {
        auto bypass = file.binding;  // no index: out-of-band allocations
        for (u64 i = 0; i < snap[first].free; ++i) f.Require(pg::AllocatePage(*file.sink, bypass, Request(ids, false)).ok(), "X.6 out-of-band allocation");
        CountingSink counting(*file.sink);
        counting.page = S;
        const auto r = pg::AllocatePage(counting, binding, Request(ids, false));
        f.Require(r.error == AW::index_inconsistent && counting.writes == 0, std::string("X.6 the stale index is detected, no write: ") + pg::AllocationWriteErrorName(r.error));
        index.Reset();
        f.Require(!index.built(), "X.6 Reset drops the cache");
        const auto healed = pg::AllocatePage(counting, binding, Request(ids, false));
        f.Require(healed.ok(), std::string("X.6 after Reset the next allocation rebuilds from the file and succeeds: ") + pg::AllocationWriteErrorName(healed.error));
        same_as_oracle(f, "X.6 healed", index, oracle_of(p, file));
      }
    }
    rep.Report("X.6 a stale index is detected and re-derived from the file", f);
  }
  {  // X.7 threads
    st::ProofFinding f;
    const auto p = fresh_copy();
    gr::OpenFile file(p, true);
    f.Require(file.ok, "X.7 open");
    if (file.ok) {
      pg::AllocationMapIndex index;
      auto binding = file.binding;
      binding.index = &index;
      f.Require(index.Build(*file.sink, binding) == AW::none, "X.7 Build");
      const u64 T0 = file.zero.total_pages, initial_free = index.free_count(), maps0 = index.map_count();
      constexpr int kThreads = 4;
      // at most 25 each, and never more than the free pages there are before any growth (some sizes create with few free pages)
      const int kEach = static_cast<int>(std::min<u64>(25, initial_free / kThreads > 1 ? initial_free / kThreads - 1 : 1));
      std::vector<std::vector<u64>> got(kThreads);
      std::vector<int> failures(kThreads, 0);
      std::atomic<bool> stop{false};
      std::atomic<int> reader_bad{0};
      gr::IdSource thread_ids[kThreads];
      std::vector<std::thread> threads;
      for (int t = 0; t < kThreads; ++t)
        threads.emplace_back([&, t] {
          d::FileDeviceCarefulWriteSink sink(file.device);  // one sink per thread over the shared, internally serialized device
          for (int i = 0; i < kEach; ++i) {
            const auto r = pg::AllocatePage(sink, binding, Request(thread_ids[t], false));
            if (r.ok()) got[t].push_back(r.page_number);
            else ++failures[t];
          }
        });
      std::thread reader([&] {
        u64 last_total = 0;
        while (!stop.load()) {
          const u64 total = index.total_pages(), free = index.free_count();
          (void)free;
          if (total < last_total || total < T0) ++reader_bad;  // the total never goes backwards (free is read separately: no snapshot invariant between the two atomics)
          last_total = total;
        }
      });
      // the management thread: three growths (case A inside the last map, then case B appending maps), published to the index
      gr::ManualGrowthResult grown[3];
      gr::IdSource growth_ids;
      const auto C = pg::AllocationMapInplaceSlotsPerPage(S);
      std::thread grower([&] {
        const u64 steps[3] = {2, C + 3, 2ull * C + 1};
        for (int g = 0; g < 3; ++g) grown[g] = gr::ManualGrow(file, steps[g], growth_ids, &index);
      });
      for (auto& th : threads) th.join();
      grower.join();
      stop = true;
      reader.join();
      std::set<u64> all;
      u64 count = 0;
      for (const auto& v : got)
        for (const auto n : v) {
          ++count;
          all.insert(n);
        }
      for (int g = 0; g < 3; ++g) f.Require(grown[g].ok, "X.7 growth " + std::to_string(g) + " completed: " + grown[g].error);
      f.Require(std::accumulate(failures.begin(), failures.end(), 0) == 0, "X.7 no allocation failed (there was free space and growth only adds)");
      f.Require(all.size() == count && count == static_cast<u64>(kThreads) * kEach, "X.7 every allocated page is distinct across threads (" + std::to_string(count) + ")");
      f.Require(reader_bad.load() == 0, "X.7 the lock-free count reader never saw the total go backwards");
      const auto zero = d::ReadFilespacePageZeroFromOpenDevice(file.device, nullptr);
      f.Require(zero.ok(), "X.7 page zero reads after concurrent growth (the file is exactly total*S long)");
      if (zero.ok()) {
        const u64 Tn = zero.record->total_pages;
        f.Require(Tn == T0 + 2 + (C + 3) + (2ull * C + 1) && gr::FileLength(p) == Tn * S, "X.7 page zero total = old total + the three growths, and the file length agrees");
        f.Require(all.empty() || *all.rbegin() < Tn, "X.7 no page at or beyond the final total was handed out");
        const auto o = gr::OracleReadChain(p, S, file.allocation_root.page_number, Tn);
        f.Require(index.total_pages() == Tn, "X.7 the index total equals page zero's");
        same_as_oracle(f, "X.7 after concurrent allocation and growth", index, o);
        f.Require(o.free_live == initial_free + (Tn - T0) - count - (o.maps.size() - maps0), "X.7 free = initial + added pages - allocations - the appended maps' own pages (independent arithmetic)");
        file.Close();
        // OLD (S3): a FINDING recorded, not asserted: the OPEN-PATH reader (ReadNativeAllocationChain...) refused this grown file with
        // physical_owner_mismatch, because it required page zero's allocation record generation (1, immutable in the map) to EQUAL page zero's own
        // page_generation, and the page-zero growth body writer requires page_generation + 1. NEW (S5, owner decision 7, 2026-12-03): the record
        // must be NO GREATER than page zero's generation, so the open-path reader accepts the grown file: asserted.
        d::FileDevice dev2;
        const bool opened2 = dev2.Open(p.string(), d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok();
        f.Require(opened2, "X.7 reopen read-only");
        if (opened2) {
          const auto read = pg::ReadNativeAllocationChainFromOpenDevice(dev2, {zero.record->bootstrap.database_uuid, zero.record->bootstrap.filespace_uuid, zero.record->bootstrap.page_size_profile_uuid}, 64ull << 20);
          f.Require(read.ok(), "X.7 the open-path reader accepts the grown file (error " + std::to_string(static_cast<int>(read.error)) + "; S5 decision 7: allocation-record generation <= page zero's)");
          (void)dev2.Close();
        }
      }
    }
    rep.Report("X.7 four allocator threads, a growth thread and a reader thread", f);
  }
  {  // X.8 broken chain
    st::ProofFinding f;
    const auto p = fresh_copy();
    gr::OpenFile file(p, true);
    f.Require(file.ok, "X.8 open");
    if (file.ok) {
      const auto o = oracle_of(p, file);
      std::vector<unsigned char> zero16(16, 0);
      f.Require(file.sink->WriteAt(o.maps[0].page * S + 256, zero16).ok(), "X.8 cut the chain after map 0");
      pg::AllocationMapIndex index;
      const auto r = index.Build(*file.sink, file.binding);
      f.Require(r == AW::invalid_map && !index.built() && index.free_count() == 0, "X.8 Build refuses the broken chain and the index stays unbuilt");
      auto binding = file.binding;
      binding.index = &index;
      CountingSink counting(*file.sink);
      f.Require(!pg::AllocatePage(counting, binding, Request(ids, false)).ok() && counting.writes == 0, "X.8 an allocation through an unbuildable index fails without a write");
    }
    rep.Report("X.8 a broken chain is refused by Build", f);
  }
  for (const auto& p : copies) {
    std::error_code e;
    fs::remove(p, e);
  }
  return rep.Finish("r0_growth_index", S, fixture);
}
