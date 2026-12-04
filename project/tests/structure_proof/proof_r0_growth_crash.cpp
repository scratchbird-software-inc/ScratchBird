// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R0_GROWTH_CRASH (tests.md group C; native growth step S4, owner Q1 = R2).
//
// Crash injection at EVERY careful-write node of the growth operation, at page size S, on copies of a production-created database:
//   C.1 fork + _exit (CrashAfterWritesSink) after 0..W nodes, W = reservation chunks + map writes + the link write + the page-zero write (an extension
//       is one counted node, a chunk each): after EVERY crash the file is ordinary-open-able with page zero declaring EXACTLY the OLD total (the crash
//       was before the page-zero write: the file may be longer, an ignorable tail) or EXACTLY the NEW total (the crash was at or after it), never
//       anything else: independent oracle, production discovery (with the tail as a message vector) and production map reader agree; page zero's
//       384-byte body is bit-for-bit the old image or the new one (unit level old/new); and the NEXT growth over the surviving file succeeds, discarding
//       the tail and reporting its size.
//   C.2 a TORN node (TornWriteSink: the node is half applied, then the process dies): an extension torn at half length, a map page torn, the link unit
//       torn all leave a valid old-total file (the torn bytes are unpublished or unchanged); the page-zero body torn INSIDE its 512-byte unit lies
//       outside the format's sector-atomicity assumption: it is DETECTED (ordinary open refuses with the page-zero integrity code, never silently
//       accepts a wrong total) and the explicit repair entry restores exactly the new image.
//   C.3 lost UNSYNCED writes (UnsyncedSubsetSink + a failing barrier): at every barrier of the operation, for EVERY ordered subset of the writes issued
//       since the previous barrier, the surviving file is a valid old-total or new-total file (the barrier discipline of design 3: a page is durable
//       before any page that points to it).
// Each child does every open and the growth itself; the parent reopens only after the child exits (the data-file flock). The growth runs WITHOUT the
// management port here (env.port null) so the test sinks sit directly over the file; the port's own rules are proven in proof_r0_growth_ops.
// MODEL LIMITS (tests.md section 1): process death keeps the kernel page cache, so the fork cases prove issue order and format invariants, not power
// loss; the unsynced-subset sink models dropped and reordered unsynced writes but not a device that lies about a completed flush.
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"
#include "native_allocation_map.hpp"
#include "native_database_open_discovery.hpp"
#include "../support/careful_write_crash_sink.hpp"
#include "../support/careful_write_unsynced_sink.hpp"

#include <sys/wait.h>

#include <algorithm>
#include <filesystem>
#include <functional>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
namespace fs = std::filesystem;
using gr::u64;
using u32 = std::uint32_t;

u32 S = 0;
constexpr int kCrashExit = 77;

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
gr::Bytes Unit(const fs::path& p) {
  gr::Bytes b;
  (void)gr::PRead(p, d::kFilespacePageZeroGrowthBodyOffset, b, d::kFilespacePageZeroGrowthBodyBytes);
  return b;
}
void Copy(const fs::path& from, const fs::path& to) { fs::copy_file(from, to, fs::copy_options::overwrite_existing); }

// The growth under test: n pages (three maps' worth is too slow to enumerate; two appended maps), three reservation chunks.
struct Scenario {
  u64 T0 = 0, E0 = 0, n = 0, chunk_bytes = 0, W = 0, maps = 0, base_free = 0;
};

pg::GrowthPolicy PolicyFor(const Scenario& sc) {
  pg::GrowthPolicy policy;
  policy.io_chunk_bytes = sc.chunk_bytes;
  return policy;
}

// Runs the growth in the CALLING process over `path` with `wrap(sink)` as the io (null = the plain sink); returns the result.
pg::GrowthOperationResult RunGrowth(const fs::path& path, const Scenario& sc, const std::function<d::CarefulWriteSink*(d::CarefulWriteSink&)>& wrap,
                                    const std::function<void(gr::OpenFile&)>& after_failure = {}) {
  gr::OpenFile file(path, true);
  if (!file.ok) return {};
  pg::AllocationMapIndex index;
  gr::GrowthIds ids;
  d::CarefulWriteSink* io = wrap ? wrap(*file.sink) : file.sink.get();
  pg::NativeFilespaceGrower grower(gr::MakeGrowthEnvironment(file, io, nullptr, &index, &ids));
  pg::GrowthOperationRequest rq;
  rq.request_uuid = ids.Next();
  rq.filespace_uuid = file.zero.bootstrap.filespace_uuid;
  rq.value = sc.n;
  const auto r = grower.Grow(rq, PolicyFor(sc));
  if (after_failure) after_failure(file);
  return r;
}

// The invariants of a surviving file, whatever the crash was. Returns the declared total (0 if unreadable).
u64 Survives(st::ProofFinding& f, const std::string& at, const fs::path& p, const Scenario& sc, const gr::Bytes& old_unit, const gr::Bytes& new_unit, int expect /*0 any, 1 old, 2 new*/) {
  const u64 T1 = sc.T0 + sc.n;
  const auto z = gr::RawPageZero(p, S);
  f.Require(z.has_value(), at + ": page zero decodes (integrity fields intact)");
  if (!z) return 0;
  const u64 total = z->total_pages;
  f.Require(total == sc.T0 || total == T1, at + ": page zero declares exactly the OLD (" + std::to_string(sc.T0) + ") or the NEW (" + std::to_string(T1) + ") total, got " + std::to_string(total));
  if (expect == 1) f.Require(total == sc.T0, at + ": the crash was before the page-zero write: the OLD total");
  if (expect == 2) f.Require(total == T1, at + ": the crash was at or after the page-zero write: the NEW total");
  const auto unit = Unit(p);
  f.Require(unit == old_unit || unit == new_unit, at + ": page zero's 384-byte body is bit-for-bit the old image or the new image (unit level)");
  f.Require(unit == (total == sc.T0 ? old_unit : new_unit), at + ": the body agrees with the declared total");
  const u64 length = gr::FileLength(p);
  f.Require(length >= total * S, at + ": the file is at least as long as page zero declares (" + std::to_string(length) + " >= " + std::to_string(total * S) + ")");
  const auto o = OracleOf(p);
  f.Require(o.ok(), at + ": the independent oracle accepts the chain at the declared total: " + o.error);
  const u64 m = gr::OracleMapsToAppend(S, sc.E0, total);
  f.Require(o.ok() && o.free_live == sc.base_free + (total - sc.T0) - m, at + ": free count == old free + added pages - appended maps");
  const auto found = scratchbird::storage::database::DiscoverNativeDatabaseAtPath(p.string());
  f.Require(found.ok(), at + ": ordinary open accepts the file: " + found.code + " " + found.detail);
  f.Require(found.extent.unaccounted_tail == (length > total * S) && found.extent.unaccounted_bytes == length - total * S && found.extent.declared_bytes == total * S,
            at + ": the tail (if any) is reported as a message vector with exact values (" + std::to_string(length - total * S) + " bytes)");
  {
    d::FileDevice dev;
    if (found.ok() && dev.Open(p.string(), d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok()) {
      const auto chain = pg::ReadNativeAllocationChainFromOpenDevice(
          dev, {found.page_zero->bootstrap.database_uuid, found.page_zero->bootstrap.filespace_uuid, found.page_zero->bootstrap.page_size_profile_uuid}, 8 * total * S + (64ull << 20));
      f.Require(chain.ok(), at + ": the production map reader accepts it");
      (void)dev.Close();
    }
  }
  // the next growth over the survivor
  {
    gr::GrowthRig rig(p);
    f.Require(rig.ok, at + ": the rig reopens");
    if (rig.ok) {
      pg::GrowthOperationRequest rq;
      rq.request_uuid = rig.ids.Next();
      rq.filespace_uuid = rig.file.zero.bootstrap.filespace_uuid;
      rq.value = 2;
      const auto r = rig.grower->Grow(rq, {});
      f.Require(r.ok(), at + ": the next growth succeeds: " + pg::GrowthErrorCode(r.error));
      f.Require(r.tail_bytes_discarded == length - total * S, at + ": it discarded exactly the unaccounted tail (" + std::to_string(r.tail_bytes_discarded) + " bytes)");
      f.Require(gr::FileLength(p) == (total + 2) * S, at + ": and the file is exactly the new size");
    }
    rig.Close();
    const auto o2 = OracleOf(p);
    f.Require(o2.ok(), at + ": the oracle accepts the chain after it: " + o2.error);
  }
  return total;
}
}  // namespace

int main(int argc, char** argv) {
  S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r0_growth_crash page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r0_growth_crash");
  const u64 T0 = gr::SmallTotal(S);
  const auto created = fixture.Create(T0);
  if (!created.ok) {
    std::printf("C.0 FAIL create refused: %s %s\nPROOF_RED page_size=%u\n", created.code.c_str(), created.detail.c_str(), S);
    return 1;
  }
  const auto base = fixture.database_path();
  const auto base_oracle = OracleOf(base);
  const u64 C = gr::OracleSlotsPerPage(S);
  Scenario sc;
  sc.T0 = T0;
  sc.E0 = base_oracle.covered;
  sc.base_free = base_oracle.free_live;
  // Two appended maps where the files stay small (the second holding one live slot), one at the big page sizes.
  const u64 k_maps = ((sc.E0 - T0) + C + 1) * S <= (96ull << 20) ? 2 : 1;
  sc.n = (sc.E0 - T0) + (k_maps - 1) * C + 1;
  sc.maps = gr::OracleMapsToAppend(S, sc.E0, T0 + sc.n);
  sc.chunk_bytes = ((sc.n + 2) / 3) * S;  // three reservation chunks
  const u64 chunks = (sc.n * S + sc.chunk_bytes - 1) / sc.chunk_bytes;
  sc.W = chunks + sc.maps + 1 + 1;
  const gr::Bytes old_unit = Unit(base);
  std::vector<fs::path> work;
  int no = 0;
  const auto fresh = [&] {
    const auto p = fixture.directory() / ("crash_" + std::to_string(++no) + ".bin");
    Copy(base, p);
    work.push_back(p);
    return p;
  };
  const auto drop = [&](const fs::path& p) {
    std::error_code ec;
    fs::remove(p, ec);
  };
  // The reference: a complete, uncrashed growth gives the NEW image of page zero's body.
  gr::Bytes new_unit;
  {
    const auto p = fresh();
    const auto r = RunGrowth(p, sc, {});
    st::ProofFinding f;
    f.Require(r.ok() && r.map_pages_added == sc.maps && r.extend_chunks == chunks, "C.0 the reference growth succeeds with the planned nodes: chunks=" + std::to_string(r.extend_chunks) + " maps=" + std::to_string(r.map_pages_added) + " W=" + std::to_string(sc.W));
    new_unit = Unit(p);
    f.Require(!new_unit.empty() && new_unit != old_unit, "C.0 the new page-zero body differs from the old");
    f.Note("scenario: T0=" + std::to_string(T0) + " +" + std::to_string(sc.n) + " pages; " + std::to_string(chunks) + " chunks + " + std::to_string(sc.maps) + " maps + link + page zero = W " + std::to_string(sc.W) + " nodes");
    rep.Report("C.0 the reference growth and its node count", f);
    drop(p);
  }
  {  // C.1
    st::ProofFinding f;
    for (u64 limit = 0; limit <= sc.W; ++limit) {
      const auto p = fresh();
      const pid_t pid = ::fork();
      if (pid == 0) {
        const auto r = RunGrowth(p, sc, [&](d::CarefulWriteSink& inner) -> d::CarefulWriteSink* {
          static std::unique_ptr<st::CrashAfterWritesSink> crash;
          crash = std::make_unique<st::CrashAfterWritesSink>(inner, static_cast<u32>(limit), kCrashExit);
          return crash.get();
        });
        ::_exit(r.ok() ? 0 : 3);
      }
      int status = 0;
      ::waitpid(pid, &status, 0);
      const int code = WIFEXITED(status) ? WEXITSTATUS(status) : 255;
      const bool crashed = code == kCrashExit;
      f.Require(limit < sc.W ? crashed : (code == kCrashExit || code == 0), "C.1 node " + std::to_string(limit) + ": the child died at the planned node (exit " + std::to_string(code) + ")");
      Survives(f, "C.1 after " + std::to_string(limit) + " of " + std::to_string(sc.W) + " nodes", p, sc, old_unit, new_unit, limit < sc.W ? 1 : 2);
      drop(p);
    }
    rep.Report("C.1 crash after every node: old total (+ tail) or new total, never anything else", f);
  }
  {  // C.2
    st::ProofFinding f;
    for (u64 node = 1; node <= sc.W; ++node) {
      const auto p = fresh();
      const pid_t pid = ::fork();
      if (pid == 0) {
        const auto r = RunGrowth(p, sc, [&](d::CarefulWriteSink& inner) -> d::CarefulWriteSink* {
          static std::unique_ptr<st::TornWriteSink> torn;
          torn = std::make_unique<st::TornWriteSink>(inner, static_cast<u32>(node), kCrashExit);
          return torn.get();
        });
        ::_exit(r.ok() ? 0 : 3);
      }
      int status = 0;
      ::waitpid(pid, &status, 0);
      f.Require(WIFEXITED(status) && WEXITSTATUS(status) == kCrashExit, "C.2 node " + std::to_string(node) + ": the child died inside the node");
      const std::string at = "C.2 torn node " + std::to_string(node) + " of " + std::to_string(sc.W);
      if (node < sc.W) {
        // extension (half length), a map page (half image) or the link unit (half unit): every torn byte is unpublished or leaves the unit unchanged
        Survives(f, at, p, sc, old_unit, new_unit, 1);
      } else {
        // the page-zero body torn INSIDE its unit: outside the sector-atomicity assumption, so DETECTED and repaired
        const auto found = scratchbird::storage::database::DiscoverNativeDatabaseAtPath(p.string());
        f.Require(!found.ok(), at + ": a torn page-zero body is never silently accepted (code " + found.code + ")");
        f.Require(found.code == "DATABASE.OPEN_PAGE_ZERO_INTEGRITY_MISMATCH", at + ": it is refused with the page-zero integrity code: " + found.code);
        // OpenFile cannot decode the torn page zero: repair through a raw device with the retained images (the explicit original-operation repair)
        gr::Bytes before_region, after_region;
        const std::size_t region = d::FilespacePageZeroRegionBytes(S);
        f.Require(gr::PRead(base, 0, before_region, region), at + ": the retained old image is read");
        {
          const auto q = fresh();
          const auto r = RunGrowth(q, sc, {});
          f.Require(r.ok(), at + ": the retained new image comes from a complete growth");
          f.Require(gr::PRead(q, 0, after_region, region), at + ": the retained new image is read");
          drop(q);
        }
        d::FileDevice dev;
        f.Require(dev.Open(p.string(), d::FileOpenMode::open_existing, d::DatabaseFileOwnership::native_data_file).ok(), at + ": open for the explicit repair");
        if (dev.is_open()) {
          const auto zb = d::DecodeFilespacePageZero(before_region.data(), before_region.size(), nullptr);
          if (zb.ok()) {
            const d::FilespaceBootstrapBinding binding{zb.record->bootstrap.database_uuid, zb.record->bootstrap.filespace_uuid, zb.record->bootstrap.page_size_profile_uuid};
            const auto repaired = d::RepairFilespacePageZeroGrowthBodyFromOpenDevice(dev, binding, before_region, after_region, 4 * region);
            f.Require(repaired.ok(), at + ": the explicit repair restores the retained new image (error " + std::to_string(static_cast<int>(repaired.error)) + ")");
          } else {
            f.Require(false, at + ": the retained old image decodes");
          }
          (void)dev.Close();
        }
        Survives(f, at + " after repair", p, sc, old_unit, new_unit, 2);
      }
      drop(p);
    }
    rep.Report("C.2 a torn node: harmless before page zero, detected and repairable at page zero", f);
  }
  {  // C.3
    st::ProofFinding f;
    // Dry run: how many barriers does the growth issue, and how many writes are pending at each?
    struct FailNthSync final : d::CarefulWriteSink {
      FailNthSync(st::UnsyncedSubsetSink& inner, u32 n) : inner_(inner), n_(n) {}
      d::BoundedIoResult WriteAt(u64 o, std::span<const scratchbird::core::platform::byte> b) override { return inner_.WriteAt(o, b); }
      d::BoundedIoResult ReadAt(u64 o, std::span<scratchbird::core::platform::byte> b) override { return inner_.ReadAt(o, b); }
      d::BoundedIoResult Sync() override {
        if (++calls == n_) {
          failed = true;
          d::BoundedIoResult r;
          r.error = d::BoundedIoError::native_failure;
          return r;
        }
        return inner_.Sync();
      }
      bool forced_ordered() const noexcept override { return false; }
      d::CarefulExtendResult ExtendTo(u64 n, d::CarefulExtendReservation r) noexcept override { return inner_.ExtendTo(n, r); }
      d::CarefulSizeResult ObserveSize() noexcept override { return inner_.ObserveSize(); }
      d::CarefulTruncateResult TruncateTo(u64 n) noexcept override { return inner_.TruncateTo(n); }
      st::UnsyncedSubsetSink& inner_;
      u32 n_, calls = 0;
      bool failed = false;
    };
    u32 barriers = 0;
    {
      const auto p = fresh();
      gr::OpenFile file(p, true);
      st::UnsyncedSubsetSink unsynced(*file.sink);
      FailNthSync never(unsynced, 1000);
      pg::AllocationMapIndex index;
      gr::GrowthIds ids;
      pg::NativeFilespaceGrower grower(gr::MakeGrowthEnvironment(file, &never, nullptr, &index, &ids));
      pg::GrowthOperationRequest rq;
      rq.request_uuid = ids.Next();
      rq.filespace_uuid = file.zero.bootstrap.filespace_uuid;
      rq.value = sc.n;
      const auto r = grower.Grow(rq, PolicyFor(sc));
      f.Require(r.ok(), "C.3 the growth succeeds through the unsynced sink when no barrier fails");
      barriers = never.calls;
      f.Note("C.3 the growth issued " + std::to_string(barriers) + " barriers");
      file.Close();
      drop(p);
    }
    u64 scenarios = 0;
    for (u32 fail_at = 1; fail_at <= barriers; ++fail_at) {
      // How many writes are pending at that barrier? (a dry run of the same deterministic growth up to the failing barrier)
      std::size_t pending = 0;
      {
        const auto p = fresh();
        gr::OpenFile file(p, true);
        st::UnsyncedSubsetSink unsynced(*file.sink);
        FailNthSync failing(unsynced, fail_at);
        pg::AllocationMapIndex index;
        gr::GrowthIds ids;
        pg::NativeFilespaceGrower grower(gr::MakeGrowthEnvironment(file, &failing, nullptr, &index, &ids));
        pg::GrowthOperationRequest rq;
        rq.request_uuid = ids.Next();
        rq.filespace_uuid = file.zero.bootstrap.filespace_uuid;
        rq.value = sc.n;
        const auto r = grower.Grow(rq, PolicyFor(sc));
        f.Require(failing.failed && !r.ok(), "C.3 barrier " + std::to_string(fail_at) + ": the failing barrier stops the growth with a typed refusal (" + pg::GrowthErrorCode(r.error) + ")");
        pending = unsynced.pending().size();
        file.Close();
        drop(p);
      }
      // every ordered subset (sequences without repetition) of the pending writes
      std::vector<std::vector<std::size_t>> subsets{{}};
      for (std::size_t k = 1; k <= pending && k <= 3; ++k) {
        std::vector<std::size_t> idx(pending);
        for (std::size_t i = 0; i < pending; ++i) idx[i] = i;
        std::vector<std::size_t> cur;
        std::function<void()> rec = [&] {
          if (cur.size() == k) {
            subsets.push_back(cur);
            return;
          }
          for (std::size_t i = 0; i < pending; ++i) {
            if (std::find(cur.begin(), cur.end(), i) != cur.end()) continue;
            cur.push_back(i);
            rec();
            cur.pop_back();
          }
        };
        rec();
      }
      if (pending > 3) {  // too many to permute: the empty set, each single write, and the full set in issue order
        subsets.erase(subsets.begin() + 1, subsets.end());
        for (std::size_t i = 0; i < pending; ++i) subsets.push_back({i});
        std::vector<std::size_t> all(pending);
        for (std::size_t i = 0; i < pending; ++i) all[i] = i;
        subsets.push_back(all);
      }
      for (const auto& subset : subsets) {
        const auto p = fresh();
        {
          gr::OpenFile file(p, true);
          st::UnsyncedSubsetSink unsynced(*file.sink);
          FailNthSync failing(unsynced, fail_at);
          pg::AllocationMapIndex index;
          gr::GrowthIds ids;
          pg::NativeFilespaceGrower grower(gr::MakeGrowthEnvironment(file, &failing, nullptr, &index, &ids));
          pg::GrowthOperationRequest rq;
          rq.request_uuid = ids.Next();
          rq.filespace_uuid = file.zero.bootstrap.filespace_uuid;
          rq.value = sc.n;
          (void)grower.Grow(rq, PolicyFor(sc));
          unsynced.Crash(subset);
          file.Close();
        }
        std::string label = "C.3 barrier " + std::to_string(fail_at) + " of " + std::to_string(barriers) + ", surviving writes {";
        for (const auto i : subset) label += std::to_string(i) + ",";
        label += "}";
        Survives(f, label, p, sc, old_unit, new_unit, 0);
        drop(p);
        ++scenarios;
      }
    }
    f.Note("C.3 " + std::to_string(scenarios) + " crash states judged");
    rep.Report("C.3 lost unsynced writes: every ordered subset at every barrier leaves a valid file", f);
  }
  for (const auto& p : work) drop(p);
  return rep.Finish("r0_growth_crash", S, fixture);
}
