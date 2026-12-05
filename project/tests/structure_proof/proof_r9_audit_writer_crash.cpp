// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R9_AUDIT_WRITER_CRASH (durable writers P2, tests.md A4; owner 2026-12-04).
//
// Crash safety of the audit chain writer at one page size S. The unit of work is ONE append that crosses a page boundary (the tail is full: the
// boundary seals the spare page's header, links the old tail, writes the entry), in two variants: the spare was prepared off the path, or the
// appender allocates it inline (allocation record + state + page image + seal + link + entry: more writes). Sweeps, each in a forked child that
// dies, followed by the parent's checks on the survivor file:
//   crash   the child exits after the k-th write, for EVERY k in [0, W]
//   torn    the k-th write reaches the file as its first half only, for EVERY write k in [1, W]
//   unsync  writes are buffered until a barrier (Sync); at the j-th barrier the child keeps exactly one subset of the buffered writes (EVERY subset of
//           the pending set at EVERY barrier) and dies: the state after a power loss that persisted that subset and no other
// After every death a NEW process-state (the parent reopens the file) must find: Load succeeds, the verifier reports no error (an unlinked empty page
// is the information ORPHAN_PAGE, a torn tail the information TORN_TAIL_IGNORED), the chain is a contiguous prefix (the head is the pre-append head or the
// post-append head, never between), the next append succeeds and the chain still verifies, and the independent NEW-PROCESS oracle accepts the file.
#include "native_audit_rig.hpp"
#include "growth_proof_main.hpp"
#include "careful_write_crash_sink.hpp"
#include "careful_write_unsynced_sink.hpp"

#include <fcntl.h>
#include <sys/wait.h>

namespace {
namespace st = scratchbird::tests;
namespace au = scratchbird::tests::audit;
namespace gr = scratchbird::tests::growth;
namespace pg = scratchbird::storage::page;
namespace d = scratchbird::storage::disk;
using C = pg::AuditChainCode;
using BoundedIoResult = d::BoundedIoResult;
using byte = scratchbird::core::platform::byte;
using u64 = scratchbird::core::platform::u64;

class CountingSink final : public d::CarefulWriteSink {
 public:
  explicit CountingSink(d::CarefulWriteSink& inner) : inner_(inner) {}
  BoundedIoResult WriteAt(u64 o, std::span<const byte> b) override { ++writes; return inner_.WriteAt(o, b); }
  BoundedIoResult ReadAt(u64 o, std::span<byte> b) override { return inner_.ReadAt(o, b); }
  BoundedIoResult Sync() override { ++syncs; return inner_.Sync(); }
  bool forced_ordered() const noexcept override { return inner_.forced_ordered(); }
  d::CarefulExtendResult ExtendTo(u64 n, d::CarefulExtendReservation r) noexcept override { return inner_.ExtendTo(n, r); }
  d::CarefulSizeResult ObserveSize() noexcept override { return inner_.ObserveSize(); }
  d::CarefulTruncateResult TruncateTo(u64 n) noexcept override { return inner_.TruncateTo(n); }
  unsigned writes = 0, syncs = 0;
 private:
  d::CarefulWriteSink& inner_;
};
// Buffers writes (UnsyncedSubsetSink); at the `at`-th Sync, keeps exactly `subset` of the pending writes and dies.
class SyncCrashSink final : public d::CarefulWriteSink {
 public:
  SyncCrashSink(d::CarefulWriteSink& inner, unsigned at, unsigned mask) : buffered_(inner), at_(at), mask_(mask) {}
  BoundedIoResult WriteAt(u64 o, std::span<const byte> b) override { return buffered_.WriteAt(o, b); }
  BoundedIoResult ReadAt(u64 o, std::span<byte> b) override { return buffered_.ReadAt(o, b); }
  BoundedIoResult Sync() override {
    ++n_;
    pending_sizes.push_back(buffered_.pending().size());
    if (at_ && n_ == at_) {
      std::vector<std::size_t> subset;
      for (std::size_t i = 0; i < buffered_.pending().size(); ++i)
        if (mask_ & (1u << i)) subset.push_back(i);
      buffered_.Crash(subset);
      _exit(77);
    }
    return buffered_.Sync();
  }
  bool forced_ordered() const noexcept override { return false; }
  d::CarefulExtendResult ExtendTo(u64 n, d::CarefulExtendReservation r) noexcept override { return buffered_.ExtendTo(n, r); }
  d::CarefulSizeResult ObserveSize() noexcept override { return buffered_.ObserveSize(); }
  d::CarefulTruncateResult TruncateTo(u64 n) noexcept override { return buffered_.TruncateTo(n); }
  std::vector<std::size_t> pending_sizes;
 private:
  st::UnsyncedSubsetSink buffered_;
  unsigned at_, mask_;
  unsigned n_ = 0;
};

std::vector<std::uint64_t> OwnedPages(const std::filesystem::path& path, std::uint32_t P, const std::string& chain_hex) {
  std::vector<std::uint64_t> pages;
  const int fd = ::open(path.c_str(), O_RDONLY);
  const std::uint64_t n = std::filesystem::file_size(path) / P;
  au::Bytes head;
  for (std::uint64_t p = 0; p < n; ++p) {
    if (!au::PReadAt(fd, p * P, head, 512)) break;
    if (std::memcmp(head.data() + 128, "SBAUDC01", 8) == 0 && au::Hex(head.data() + 144, 16) == chain_hex) pages.push_back(p);
  }
  ::close(fd);
  return pages;
}
}  // namespace

int main(int argc, char** argv) {
  if (const int child = au::OracleChildMain(argc, argv); child >= 0) return child;
  const std::uint32_t S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r9_audit_writer_crash page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r9_audit_writer_crash");
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("PROOF_RED r9_audit_writer_crash page_size=%u failures=1\nFIRST_FAILING_LINE create %s\n", S, created.code.c_str());
    return 1;
  }
  const std::string self = argv[0][0] == '/' ? std::string(argv[0]) : (std::filesystem::current_path() / argv[0]).string();
  const std::uint32_t slots = (S - 512) / 512;
  std::string chain_hex;
  std::uint64_t pre_entries = 0;
  {  // the base file: the tail page is FULL, so the next append crosses a boundary
    st::ProofFinding f;
    au::AuditRig rig(fixture.database_path());
    f.Require(rig.ok, "the rig opens and loads: " + rig.error);
    if (rig.ok) {
      while (rig.chain->head().tail_used < slots) f.Require(rig.chain->Append(*rig.file.sink, rig.Request(17, au::TestUuid(5), 5, 5)).ok(), "fill the tail");
      pre_entries = rig.chain->head().entries;
      chain_hex = au::Hex(rig.binding.chain_uuid.bytes.data(), 16);
    }
    rig.Close();
    rep.Report("A4.0 base file: a chain whose tail page is full", f);
  }
  const auto base_path = fixture.CopyDatabaseTo("base.sdb");

  // runs the append in a forked child with `wrap(sink)` as its sink; returns the child's exit status
  const auto run_child = [&](const std::filesystem::path& work, bool prepared, const std::function<d::CarefulWriteSink*(d::CarefulWriteSink&, std::vector<std::unique_ptr<d::CarefulWriteSink>>&)>& wrap) {
    const pid_t pid = ::fork();
    if (pid == 0) {
      au::AuditRig rig(work);
      if (!rig.ok) _exit(40);
      if (prepared && !rig.chain->PrepareSpare(*rig.file.sink).prepared) _exit(41);
      std::vector<std::unique_ptr<d::CarefulWriteSink>> keep;
      auto* sink = wrap(*rig.file.sink, keep);
      const auto r = rig.chain->Append(*sink, rig.Request(18, au::TestUuid(6), 6, 6));
      _exit(r.ok() ? 0 : 42);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 99;
  };
  const auto check_survivor = [&](const std::filesystem::path& work, const std::string& what, st::ProofFinding& f) {
    {
      au::AuditRig rig(work);
      f.Require(rig.ok, what + ": the survivor loads: " + rig.error);
      if (rig.ok) {
        const auto head = rig.chain->head();
        f.Require(head.entries == pre_entries || head.entries == pre_entries + 1, what + ": the head is the pre- or the post-append head, never between (" + std::to_string(head.entries) + ")");
        pg::AuditVerifyOptions options;
        options.chain_owned_pages = OwnedPages(work, S, chain_hex);
        const auto report = pg::VerifyAuditChain(*rig.file.sink, rig.binding, options);
        f.Require(report.clean(), what + ": the verifier reports no error: " + std::string(pg::AuditChainCodeString(report.first_error)));
        const auto next = rig.chain->Append(*rig.file.sink, rig.Request(18, au::TestUuid(8), 8, 8));
        f.Require(next.ok() && next.ordinal == head.entries, what + ": the next append succeeds: " + std::string(pg::AuditChainCodeString(next.error)));
        const auto again = pg::VerifyAuditChain(*rig.file.sink, rig.binding, options);
        f.Require(again.clean() && again.walk.head.entries == head.entries + 1, what + ": the chain still verifies after the next append");
      }
      rig.Close();
    }
    const auto run = au::RunOracleInNewProcess(self, work, S);
    f.Require(run.ran && run.error.empty(), what + ": the new-process oracle accepts the survivor: " + run.error);
  };

  for (const bool prepared : {false, true}) {
    const std::string variant = prepared ? "spare-prepared" : "spare-inline";
    // measure W (writes) and the barriers of one append
    unsigned W = 0;
    std::vector<std::size_t> pending_sizes;
    {
      const auto work = fixture.CopyDatabaseTo("measure.sdb");
      au::AuditRig rig(work);
      if (prepared && rig.ok) (void)rig.chain->PrepareSpare(*rig.file.sink);
      CountingSink counting(*rig.file.sink);
      const auto r = rig.ok ? rig.chain->Append(counting, rig.Request(18, au::TestUuid(6), 6, 6)) : pg::AuditAppendResult{};
      W = counting.writes;
      rig.Close();
      std::error_code ec;
      std::filesystem::remove(work, ec);
      st::ProofFinding f;
      f.Require(r.ok() && r.boundary_crossed, variant + ": the measured append crosses a boundary");
      f.Require(W >= 3, variant + ": a boundary append issues at least 3 writes (seal, link, entry): W = " + std::to_string(W));
      f.Note(variant + ": W = " + std::to_string(W) + " writes, " + std::to_string(counting.syncs) + " syncs");
      rep.Report("A4.1 " + variant + ": measured boundary append", f);
    }
    {  // crash after write k, k = 0..W
      st::ProofFinding f;
      for (unsigned k = 0; k <= W + 1; ++k) {  // k = W dies after the last write, before the append returns; k = W + 1 never dies
        const auto work = fixture.CopyDatabaseTo("crash.sdb");
        const int status = run_child(work, prepared, [&](d::CarefulWriteSink& inner, auto& keep) {
          keep.push_back(std::make_unique<st::CrashAfterWritesSink>(inner, k, 77));
          return keep.back().get();
        });
        f.Require(status == (k <= W ? 77 : 0), variant + " crash k=" + std::to_string(k) + ": child exit " + std::to_string(status));
        check_survivor(work, variant + " crash k=" + std::to_string(k), f);
        std::error_code ec;
        std::filesystem::remove(work, ec);
        if (!f.ok) break;
      }
      rep.Report("A4.2 " + variant + ": crash after EVERY write k in [0, W] (and a run that never dies)", f);
    }
    {  // torn write k = 1..W
      st::ProofFinding f;
      for (unsigned k = 1; k <= W; ++k) {
        const auto work = fixture.CopyDatabaseTo("torn.sdb");
        const int status = run_child(work, prepared, [&](d::CarefulWriteSink& inner, auto& keep) {
          keep.push_back(std::make_unique<st::TornWriteSink>(inner, k, 77));
          return keep.back().get();
        });
        f.Require(status == 77, variant + " torn k=" + std::to_string(k) + ": child exit " + std::to_string(status));
        check_survivor(work, variant + " torn k=" + std::to_string(k), f);
        std::error_code ec;
        std::filesystem::remove(work, ec);
        if (!f.ok) break;
      }
      rep.Report("A4.3 " + variant + ": torn write at EVERY write", f);
    }
    {  // unsynced subsets: every subset of the pending writes at every barrier
      st::ProofFinding f;
      std::size_t cases = 0;
      {
        const auto work = fixture.CopyDatabaseTo("probe.sdb");
        au::AuditRig rig(work);
        if (prepared && rig.ok) (void)rig.chain->PrepareSpare(*rig.file.sink);
        SyncCrashSink probe(*rig.file.sink, 0, 0);
        const auto r = rig.ok ? rig.chain->Append(probe, rig.Request(18, au::TestUuid(6), 6, 6)) : pg::AuditAppendResult{};
        f.Require(r.ok(), variant + ": the buffered probe append succeeds");
        pending_sizes = probe.pending_sizes;
        rig.Close();
        std::error_code ec;
        std::filesystem::remove(work, ec);
      }
      for (unsigned barrier = 1; barrier <= pending_sizes.size() && f.ok; ++barrier) {
        const std::size_t m = pending_sizes[barrier - 1];
        f.Require(m <= 8, variant + ": at most 8 writes are pending at a barrier (all subsets are enumerated)");
        for (unsigned mask = 0; mask < (1u << std::min<std::size_t>(m, 8)) && f.ok; ++mask) {
          const auto work = fixture.CopyDatabaseTo("unsynced.sdb");
          const int status = run_child(work, prepared, [&](d::CarefulWriteSink& inner, auto& keep) {
            keep.push_back(std::make_unique<SyncCrashSink>(inner, barrier, mask));
            return keep.back().get();
          });
          f.Require(status == 77, variant + " unsynced barrier=" + std::to_string(barrier) + " mask=" + std::to_string(mask) + ": child exit " + std::to_string(status));
          check_survivor(work, variant + " unsynced barrier=" + std::to_string(barrier) + " mask=" + std::to_string(mask), f);
          ++cases;
          std::error_code ec;
          std::filesystem::remove(work, ec);
        }
      }
      f.Note(variant + ": " + std::to_string(cases) + " (barrier, subset) cases over " + std::to_string(pending_sizes.size()) + " barriers");
      rep.Report("A4.4 " + variant + ": every subset of the unsynced writes at every barrier", f);
    }
  }
  std::error_code ec;
  std::filesystem::remove(base_path, ec);
  return rep.Finish("r9_audit_writer_crash", S, fixture);
}
