// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R0_GROWTH_DISKFULL (tests.md group D; native growth step S4).
//
// Refusals of the growth operation at page size S, every one with its OWN code, every one leaving the file valid (page zero declares the old total,
// the oracle and the production readers accept it, an unaccounted tail at most), on copies of a production-created database removed at the end:
//   D.1 disk-full surfaces from the RESERVATION, before any map or page write: a real kernel refusal (a child with RLIMIT_FSIZE) is
//       STORAGE.GROWTH.FILE_SIZE_LIMIT and the file is trimmed back; link-time wraps of posix_fallocate give STORAGE.GROWTH.DEVICE_FULL (ENOSPC),
//       STORAGE.GROWTH.QUOTA_EXCEEDED (EDQUOT) and STORAGE.GROWTH.RESERVATION_FAILED (EIO); EOPNOTSUPP makes a logical extension that the default policy
//       REFUSES (STORAGE.GROWTH.RESERVATION_UNSUPPORTED, trimmed) and the allow-logical policy accepts; after each, the same growth succeeds once the cause is gone;
//   D.2 the host free-space guard (a policy VALUE passed by the caller): a reserve above what the volume has is STORAGE.GROWTH.HOST_SPACE_GUARD with no
//       I/O at all; reserve 0 turns the guard off; nothing is ever written to fill a volume;
//   D.3 a read-only device is STORAGE.GROWTH.READ_ONLY, unchanged; a sink that cannot extend is STORAGE.GROWTH.EXTEND_UNSUPPORTED;
//   D.4 shrink and no-op requests are STORAGE.GROWTH.SHRINK_REFUSED / NO_CHANGE_REQUESTED; a request past the platform extent is SIZE_OVERFLOW; the policy
//       bounds are AT_MAXIMUM, ACTION_TOO_LARGE, TOO_MANY_MAPS, CHAIN_LIMIT; a nil request is REQUEST_INVALID; a damaged chain is INDEX_UNAVAILABLE; a file
//       shorter than page zero declares is FILE_SHORTER_THAN_DECLARED; none of them writes a byte;
//   D.5 a failure injected at EVERY I/O call of the operation (a fault sink over the real file): each has its own code (PAGE_ZERO_UNREADABLE,
//       MAP_WRITE_FAILED, LINK_READ_FAILED, LINK_WRITE_FAILED, PAGE_ZERO_COMMIT_FAILED with uncertain_effect where the write may have landed,
//       EXTEND_SYNC_FAILED, MAP_SYNC_FAILED, LINK_SYNC_FAILED, SIZE_OBSERVATION_FAILED, TAIL_DISCARD_FAILED, TAIL_SYNC_FAILED), the file stays valid, and
//       after an uncertain commit the stale index is refused (INDEX_STALE) until it is re-derived from the file;
//   D.6 every GrowthError value has its own non-empty "STORAGE.GROWTH.*" code (distinct), the catalogued STORAGE.GROWTH.RETRY_CONFLICT among them.
// Ends by asserting only the database file exists. MODEL LIMITS: disk-full is exercised through RLIMIT_FSIZE and link-time wraps (this executable
// only), never by filling a real filesystem.
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"
#include "native_allocation_map.hpp"
#include "native_database_open_discovery.hpp"

#include <sys/resource.h>
#include <sys/wait.h>

#include <csignal>
#include <cerrno>
#include <filesystem>
#include <set>

extern "C" int __real_posix_fallocate(int, off_t, off_t);
extern "C" int __real_posix_fallocate64(int, off_t, off_t);
namespace {
int g_fallocate_mode = 0;  // 0 real, 1 ENOSPC, 2 EDQUOT, 3 EOPNOTSUPP, 4 EIO
int Faulted(int fd, off_t offset, off_t length, int (*real)(int, off_t, off_t)) {
  switch (g_fallocate_mode) {
    case 1: return ENOSPC;
    case 2: return EDQUOT;
    case 3: return EOPNOTSUPP;
    case 4: return EIO;
    default: return real(fd, offset, length);
  }
}
}  // namespace
extern "C" int __wrap_posix_fallocate(int fd, off_t offset, off_t length) { return Faulted(fd, offset, length, __real_posix_fallocate); }
extern "C" int __wrap_posix_fallocate64(int fd, off_t offset, off_t length) { return Faulted(fd, offset, length, __real_posix_fallocate64); }

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
namespace fs = std::filesystem;
using gr::u64;
using u32 = std::uint32_t;
using GE = pg::GrowthError;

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
// The file is a valid database declaring exactly `total` pages (an unaccounted tail allowed): oracle, ordinary open, production map reader.
void Valid(st::ProofFinding& f, const std::string& at, const fs::path& p, u64 total) {
  const auto z = gr::RawPageZero(p, S);
  f.Require(z && z->total_pages == total, at + ": page zero declares exactly " + std::to_string(total) + " pages");
  f.Require(gr::FileLength(p) >= total * S, at + ": the file is at least that long");
  const auto o = OracleOf(p);
  f.Require(o.ok(), at + ": the oracle accepts the chain: " + o.error);
  const auto found = scratchbird::storage::database::DiscoverNativeDatabaseAtPath(p.string());
  f.Require(found.ok(), at + ": ordinary open accepts it: " + found.code);
  d::FileDevice dev;
  if (found.ok() && dev.Open(p.string(), d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok()) {
    const auto chain = pg::ReadNativeAllocationChainFromOpenDevice(
        dev, {found.page_zero->bootstrap.database_uuid, found.page_zero->bootstrap.filespace_uuid, found.page_zero->bootstrap.page_size_profile_uuid}, 8 * total * S + (64ull << 20));
    f.Require(chain.ok(), at + ": the production map reader accepts it");
    (void)dev.Close();
  }
}
pg::GrowthOperationRequest Req(gr::GrowthIds& ids, const gr::OpenFile& file, u64 value, pg::GrowthMode mode = pg::GrowthMode::by_pages) {
  pg::GrowthOperationRequest rq;
  rq.request_uuid = ids.Next();
  rq.filespace_uuid = file.zero.bootstrap.filespace_uuid;
  rq.mode = mode;
  rq.value = value;
  return rq;
}
// Fails the n-th call of one kind (1-based), otherwise passes through. Used over the real FileDeviceCarefulWriteSink.
class FaultSink final : public d::CarefulWriteSink {
 public:
  explicit FaultSink(d::CarefulWriteSink& inner) : inner_(inner) {}
  u32 fail_write = 0, fail_read = 0, fail_sync = 0, fail_observe = 0;
  bool fail_truncate = false, no_extend = false;
  u32 writes = 0, reads = 0, syncs = 0, observes = 0;
  d::BoundedIoResult WriteAt(u64 o, std::span<const scratchbird::core::platform::byte> b) override {
    if (++writes == fail_write) return Fail(d::BoundedIoOperation::write, o, b.size());
    return inner_.WriteAt(o, b);
  }
  d::BoundedIoResult ReadAt(u64 o, std::span<scratchbird::core::platform::byte> b) override {
    if (++reads == fail_read) return Fail(d::BoundedIoOperation::read, o, b.size());
    return inner_.ReadAt(o, b);
  }
  d::BoundedIoResult Sync() override {
    if (++syncs == fail_sync) return Fail(d::BoundedIoOperation::sync, 0, 0);
    return inner_.Sync();
  }
  bool forced_ordered() const noexcept override { return false; }
  d::CarefulExtendResult ExtendTo(u64 n, d::CarefulExtendReservation r) noexcept override { return no_extend ? d::CarefulExtendResult{} : inner_.ExtendTo(n, r); }
  d::CarefulSizeResult ObserveSize() noexcept override {
    if (++observes == fail_observe) return {};
    return inner_.ObserveSize();
  }
  d::CarefulTruncateResult TruncateTo(u64 n) noexcept override {
    if (fail_truncate) {
      d::CarefulTruncateResult r;
      r.error = d::CarefulTruncateError::truncate_failed;
      return r;
    }
    return inner_.TruncateTo(n);
  }

 private:
  static d::BoundedIoResult Fail(d::BoundedIoOperation op, u64 o, std::size_t n) {
    d::BoundedIoResult r;
    r.operation = op;
    r.error = d::BoundedIoError::native_failure;
    r.offset = o;
    r.requested_bytes = n;
    return r;
  }
  d::CarefulWriteSink& inner_;
};
}  // namespace

int main(int argc, char** argv) {
  S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r0_growth_diskfull page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r0_growth_diskfull");
  const u64 T0 = gr::SmallTotal(S);
  const auto created = fixture.Create(T0);
  if (!created.ok) {
    std::printf("D.0 FAIL create refused: %s %s\nPROOF_RED page_size=%u\n", created.code.c_str(), created.detail.c_str(), S);
    return 1;
  }
  const auto base = fixture.database_path();
  const auto base_oracle = OracleOf(base);
  const u64 E0 = base_oracle.covered, C = gr::OracleSlotsPerPage(S);
  const u64 N = (E0 - T0) + 1;  // one appended map holding one live slot: every phase (extend, map, link, page zero) is exercised
  std::vector<fs::path> work;
  int no = 0;
  const auto fresh = [&] {
    const auto p = fixture.directory() / ("full_" + std::to_string(++no) + ".bin");
    fs::copy_file(base, p, fs::copy_options::overwrite_existing);
    work.push_back(p);
    return p;
  };
  const auto digest = [](const fs::path& p) { return st::NativeProofFixture::DigestOf(p); };
  // Grow N pages on `p` through a FRESH rig (with the port), expecting `expect`; the file must be valid at T0 afterwards; then (cause gone) grow again.
  const auto refused_then_ok = [&](st::ProofFinding& f, const std::string& at, const fs::path& p, GE expect, const pg::GrowthPolicy& policy, int mode, const char* code) {
    gr::GrowthRig rig(p);
    f.Require(rig.ok, at + ": rig " + rig.error);
    if (!rig.ok) return;
    g_fallocate_mode = mode;
    pg::GrowthOperationRequest rq;
    rq.request_uuid = rig.ids.Next();
    rq.filespace_uuid = rig.file.zero.bootstrap.filespace_uuid;
    rq.value = N;
    const auto r = rig.grower->Grow(rq, policy);
    g_fallocate_mode = 0;
    f.Require(r.error == expect && std::string(pg::GrowthErrorCode(r.error)) == code, at + ": refused with " + code + " (got " + pg::GrowthErrorCode(r.error) + ")");
    f.Require(!r.committed && rig.index.total_pages() == T0, at + ": nothing committed, the index is unchanged");
    f.Require(gr::FileLength(p) == T0 * S && !r.tail_left, at + ": the failed extension was trimmed back: the file is exactly the old size (" + std::to_string(gr::FileLength(p)) + ")");
    rig.Close();
    Valid(f, at, p, T0);
    gr::GrowthRig again(p);
    if (again.ok) {
      pg::GrowthOperationRequest rq2;
      rq2.request_uuid = again.ids.Next();
      rq2.filespace_uuid = again.file.zero.bootstrap.filespace_uuid;
      rq2.value = N;
      const auto r2 = again.grower->Grow(rq2, policy.require_native_reservation ? policy : pg::GrowthPolicy{});
      f.Require(r2.ok(), at + ": once the cause is gone the same growth succeeds: " + pg::GrowthErrorCode(r2.error));
    }
    again.Close();
  };

  {  // D.1
    st::ProofFinding f;
    {  // a real kernel refusal: RLIMIT_FSIZE in a child
      const auto p = fresh();
      const pid_t pid = ::fork();
      if (pid == 0) {
        ::signal(SIGXFSZ, SIG_IGN);
        struct rlimit lim {};
        lim.rlim_cur = lim.rlim_max = T0 * S + 2 * S;
        ::setrlimit(RLIMIT_FSIZE, &lim);
        gr::GrowthRig rig(p);
        if (!rig.ok) ::_exit(10);
        pg::GrowthOperationRequest rq;
        rq.request_uuid = rig.ids.Next();
        rq.filespace_uuid = rig.file.zero.bootstrap.filespace_uuid;
        rq.value = N;
        const auto r = rig.grower->Grow(rq, {});
        const bool code = r.error == GE::file_size_limit && std::string(pg::GrowthErrorCode(r.error)) == "STORAGE.GROWTH.FILE_SIZE_LIMIT";
        rig.Close();
        ::_exit(code && !r.committed && gr::FileLength(p) == T0 * S ? 0 : 11);
      }
      int status = 0;
      ::waitpid(pid, &status, 0);
      f.Require(WIFEXITED(status) && WEXITSTATUS(status) == 0, "D.1 a real RLIMIT_FSIZE refusal is STORAGE.GROWTH.FILE_SIZE_LIMIT, nothing committed, the file trimmed back (child exit " + std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : 255) + ")");
      Valid(f, "D.1 after the RLIMIT_FSIZE refusal", p, T0);
    }
    refused_then_ok(f, "D.1 ENOSPC", fresh(), GE::device_full, {}, 1, "STORAGE.GROWTH.DEVICE_FULL");
    refused_then_ok(f, "D.1 EDQUOT", fresh(), GE::quota_exceeded, {}, 2, "STORAGE.GROWTH.QUOTA_EXCEEDED");
    refused_then_ok(f, "D.1 EIO", fresh(), GE::reservation_failed, {}, 4, "STORAGE.GROWTH.RESERVATION_FAILED");
    refused_then_ok(f, "D.1 EOPNOTSUPP with a native reservation required", fresh(), GE::reservation_unsupported, {}, 3, "STORAGE.GROWTH.RESERVATION_UNSUPPORTED");
    {  // the allow-logical policy accepts the logical extension
      const auto p = fresh();
      gr::GrowthRig rig(p);
      f.Require(rig.ok, "D.1 rig");
      if (rig.ok) {
        pg::GrowthPolicy policy;
        policy.require_native_reservation = false;
        g_fallocate_mode = 3;
        pg::GrowthOperationRequest rq;
        rq.request_uuid = rig.ids.Next();
        rq.filespace_uuid = rig.file.zero.bootstrap.filespace_uuid;
        rq.value = N;
        const auto r = rig.grower->Grow(rq, policy);
        g_fallocate_mode = 0;
        f.Require(r.ok() && gr::FileLength(p) == (T0 + N) * S, std::string("D.1 EOPNOTSUPP with allow-logical: the growth succeeds on a logical extension: ") + pg::GrowthErrorCode(r.error));
      }
      rig.Close();
      Valid(f, "D.1 after the logical extension", p, T0 + N);
    }
    rep.Report("D.1 disk-full surfaces from the reservation, with its own code each", f);
  }
  {  // D.2 host guard
    st::ProofFinding f;
    const auto p = fresh();
    gr::GrowthRig rig(p);
    f.Require(rig.ok, "D.2 rig");
    if (rig.ok) {
      const auto before = digest(p);
      pg::GrowthPolicy policy;
      policy.device_free_space_reserve_bytes = 1ull << 62;  // far above any volume: the guard must refuse
      pg::GrowthOperationRequest rq;
      rq.request_uuid = rig.ids.Next();
      rq.filespace_uuid = rig.file.zero.bootstrap.filespace_uuid;
      rq.value = N;
      const auto r = rig.grower->Grow(rq, policy);
      f.Require(r.error == GE::host_space_guard && std::string(pg::GrowthErrorCode(r.error)) == "STORAGE.GROWTH.HOST_SPACE_GUARD", std::string("D.2 a host reserve above what the volume has: ") + pg::GrowthErrorCode(r.error));
      f.Require(digest(p) == before, "D.2 the guard refused with no I/O at all (the file is byte-identical)");
      pg::GrowthPolicy off;  // reserve 0: the guard is off
      pg::GrowthOperationRequest rq2 = rq;
      rq2.request_uuid = rig.ids.Next();
      const auto r2 = rig.grower->Grow(rq2, off);
      f.Require(r2.ok(), std::string("D.2 reserve 0 turns the guard off and the growth proceeds: ") + pg::GrowthErrorCode(r2.error));
    }
    rig.Close();
    rep.Report("D.2 the host free-space guard (a policy value, never a fill)", f);
  }
  {  // D.3 read-only, no extend seam
    st::ProofFinding f;
    const auto p = fresh();
    {
      gr::OpenFile ro(p, false);
      f.Require(ro.ok, "D.3 read-only open");
      if (ro.ok) {
        const auto before = digest(p);
        pg::AllocationMapIndex index;
        gr::GrowthIds ids;
        pg::NativeFilespaceGrower grower(gr::MakeGrowthEnvironment(ro, ro.sink.get(), nullptr, &index, &ids));
        const auto r = grower.Grow(Req(ids, ro, N), {});
        f.Require(r.error == GE::read_only && std::string(pg::GrowthErrorCode(r.error)) == "STORAGE.GROWTH.READ_ONLY", std::string("D.3 a read-only device: ") + pg::GrowthErrorCode(r.error));
        ro.Close();
        f.Require(digest(p) == before, "D.3 nothing changed");
      }
    }
    {
      gr::OpenFile file(p, true);
      f.Require(file.ok, "D.3 open");
      if (file.ok) {
        FaultSink sink(*file.sink);
        sink.no_extend = true;
        pg::AllocationMapIndex index;
        gr::GrowthIds ids;
        pg::NativeFilespaceGrower grower(gr::MakeGrowthEnvironment(file, &sink, nullptr, &index, &ids));
        const auto r = grower.Grow(Req(ids, file, N), {});
        f.Require(r.error == GE::extend_unsupported && std::string(pg::GrowthErrorCode(r.error)) == "STORAGE.GROWTH.EXTEND_UNSUPPORTED", std::string("D.3 a sink that cannot extend: ") + pg::GrowthErrorCode(r.error));
      }
    }
    Valid(f, "D.3", p, T0);
    rep.Report("D.3 read-only device; a sink that cannot extend", f);
  }
  {  // D.4 admission refusals
    st::ProofFinding f;
    const auto p = fresh();
    {
      gr::GrowthRig rig(p);
      f.Require(rig.ok, "D.4 rig");
      if (rig.ok) {
        const auto before = digest(p);
        const auto code = [](const pg::GrowthOperationResult& r) { return std::string(pg::GrowthErrorCode(r.error)); };
        const auto req = [&](u64 v, pg::GrowthMode m = pg::GrowthMode::by_pages) { return Req(rig.ids, rig.file, v, m); };
        auto r = rig.grower->Grow(req(T0 - 1, pg::GrowthMode::to_total), {});
        f.Require(r.error == GE::shrink_refused && code(r) == "STORAGE.GROWTH.SHRINK_REFUSED", "D.4 a request below the current total is a shrink request, refused: " + code(r));
        r = rig.grower->Grow(req(T0, pg::GrowthMode::to_total), {});
        f.Require(r.error == GE::no_change_requested && code(r) == "STORAGE.GROWTH.NO_CHANGE_REQUESTED", "D.4 a request for the current total changes nothing: " + code(r));
        r = rig.grower->Grow(req(~0ull - 5), {});
        f.Require(r.error == GE::size_overflow && code(r) == "STORAGE.GROWTH.SIZE_OVERFLOW", "D.4 pages past u64: " + code(r));
        r = rig.grower->Grow(req((1ull << 63) / S + 1), {});
        f.Require(r.error == GE::size_overflow, "D.4 a size past the platform file extent: " + code(r));
        pg::GrowthPolicy pol;
        pol.max_total_pages = T0 + 10;
        r = rig.grower->Grow(req(11), pol);
        f.Require(r.error == GE::at_maximum && code(r) == "STORAGE.GROWTH.AT_MAXIMUM", "D.4 the policy maximum total: " + code(r));
        pol = {};
        pol.max_pages_per_action = 9;
        r = rig.grower->Grow(req(10), pol);
        f.Require(r.error == GE::action_too_large && code(r) == "STORAGE.GROWTH.ACTION_TOO_LARGE", "D.4 the policy pages per action: " + code(r));
        pol = {};
        pol.max_maps_per_growth = 1;
        r = rig.grower->Grow(req(E0 - T0 + 3 * C), pol);
        f.Require(r.error == GE::too_many_maps && code(r) == "STORAGE.GROWTH.TOO_MANY_MAPS", "D.4 the policy maps per growth (the caller splits the growth): " + code(r));
        pol = {};
        pol.maximum_chain_pages = base_oracle.maps.size();
        r = rig.grower->Grow(req(E0 - T0 + C), pol);
        f.Require(r.error == GE::chain_limit && code(r) == "STORAGE.GROWTH.CHAIN_LIMIT", "D.4 the policy chain length: " + code(r));
        pg::GrowthOperationRequest nil = req(5);
        nil.request_uuid = {};
        r = rig.grower->Grow(nil, {});
        f.Require(r.error == GE::request_invalid && code(r) == "STORAGE.GROWTH.REQUEST_INVALID", "D.4 a nil request UUID: " + code(r));
        r = rig.grower->Grow(req(0), {});
        f.Require(r.error == GE::request_invalid, "D.4 a zero request: " + code(r));
        f.Require(digest(p) == before && rig.index.total_pages() == T0, "D.4 none of them wrote a byte");
      }
      rig.Close();
    }
    {  // a file shorter than page zero declares: opened (page zero read) BEFORE it is cut, so the grower sees the damaged file
      const auto q = fresh();
      gr::OpenFile file(q, true);
      f.Require(file.ok && file.sink->TruncateTo(T0 * S - S).ok(), "D.4 the file is cut one page short of what page zero declares");
      if (file.ok) {
        pg::AllocationMapIndex index;
        gr::GrowthIds ids;
        pg::NativeFilespaceGrower grower(gr::MakeGrowthEnvironment(file, file.sink.get(), nullptr, &index, &ids));
        const auto r = grower.Grow(Req(ids, file, 3), {});
        f.Require(r.error == GE::file_shorter_than_declared && std::string(pg::GrowthErrorCode(r.error)) == "STORAGE.GROWTH.FILE_SHORTER_THAN_DECLARED", std::string("D.4 a file shorter than declared (damaged) is refused: ") + pg::GrowthErrorCode(r.error));
        f.Require(gr::FileLength(q) == T0 * S - S, "D.4 and left exactly as it was");
      }
    }
    {  // a damaged chain: the index cannot be built
      const auto q = fresh();
      const auto zero = gr::RawPageZero(q, S);
      u64 root = 0;
      if (zero)
        for (const auto& r : zero->roots)
          if (r.kind == 3) root = r.page_number;
      {
        gr::OpenFile file(q, true);
        std::vector<scratchbird::core::platform::byte> junk(16, 0x5A);
        f.Require(file.ok && file.sink->WriteAt(root * S + 128, junk).ok() && file.sink->Sync().ok(), "D.4 the first map page's family magic is destroyed");
      }
      gr::GrowthRig rig(q);
      if (rig.ok) {
        const auto r = rig.grower->Grow(Req(rig.ids, rig.file, 3), {});
        f.Require(r.error == GE::index_unavailable && std::string(pg::GrowthErrorCode(r.error)) == "STORAGE.GROWTH.INDEX_UNAVAILABLE", std::string("D.4 a damaged chain: ") + pg::GrowthErrorCode(r.error));
        f.Require(gr::FileLength(q) == T0 * S, "D.4 nothing was extended");
      }
      rig.Close();
    }
    rep.Report("D.4 shrink, no-op, overflow, policy bounds, invalid, short file, damaged chain: refused before any write", f);
  }
  {  // D.5 injected failures
    st::ProofFinding f;
    // Each case: a fault sink over the real file (env.port null); the fault is the n-th call of one kind in a growth with one appended map and no tail.
    // Call order of one growth (no tail): reads: 1 page zero, 2 link read, 3 body preimage, 4 body readback; writes: 1 map, 2 link, 3 body; syncs: 1 extend,
    // 2 map, 3 link, 4 body; observes: 1 G1, 2.. extension/commit checks.
    struct Case {
      const char* name;
      std::function<void(FaultSink&)> arm;
      GE expect;
      bool uncertain;
      bool pre_tail;
      u64 expected_total;  // 0: either (an uncertain commit)
    };
    const std::vector<Case> cases{
        {"read 1 (page zero)", [](FaultSink& s) { s.fail_read = 1; }, GE::page_zero_unreadable, false, false, T0},
        {"write 1 (the appended map page)", [](FaultSink& s) { s.fail_write = 1; }, GE::map_write_failed, false, false, T0},
        {"sync 1 (after the extension)", [](FaultSink& s) { s.fail_sync = 1; }, GE::extend_sync_failed, false, false, T0},
        {"sync 2 (after the map pages)", [](FaultSink& s) { s.fail_sync = 2; }, GE::map_sync_failed, false, false, T0},
        {"read 2 (the last old map, for the link)", [](FaultSink& s) { s.fail_read = 2; }, GE::link_read_failed, false, false, T0},
        {"write 2 (the link unit)", [](FaultSink& s) { s.fail_write = 2; }, GE::link_write_failed, true, false, T0},
        {"sync 3 (after the link)", [](FaultSink& s) { s.fail_sync = 3; }, GE::link_sync_failed, true, false, T0},
        {"read 3 (the page-zero body preimage)", [](FaultSink& s) { s.fail_read = 3; }, GE::page_zero_commit_failed, false, false, T0},
        {"write 3 (the page-zero body)", [](FaultSink& s) { s.fail_write = 3; }, GE::page_zero_commit_failed, true, false, T0},
        {"sync 4 (the page-zero body)", [](FaultSink& s) { s.fail_sync = 4; }, GE::page_zero_commit_failed, true, false, 0},
        {"read 4 (the page-zero readback)", [](FaultSink& s) { s.fail_read = 4; }, GE::page_zero_commit_failed, true, false, 0},
        {"observe 1 (the size)", [](FaultSink& s) { s.fail_observe = 1; }, GE::size_observation_failed, false, false, T0},
        {"truncate of a tail", [](FaultSink& s) { s.fail_truncate = true; }, GE::tail_discard_failed, false, true, T0},
        {"sync 1 with a tail (after the tail discard)", [](FaultSink& s) { s.fail_sync = 1; }, GE::tail_sync_failed, false, true, T0},
    };
    std::set<std::string> seen_codes;
    for (const auto& c : cases) {
      const auto p = fresh();
      const std::string at = std::string("D.5 ") + c.name;
      if (c.pre_tail) {
        gr::OpenFile raw(p, true);
        f.Require(raw.ok && raw.sink->ExtendTo(T0 * S + 2 * S, d::CarefulExtendReservation::require_native).ok(), at + ": a tail is made first");
      }
      gr::OpenFile file(p, true);
      f.Require(file.ok, at + ": open");
      if (!file.ok) continue;
      pg::AllocationMapIndex index;
      gr::GrowthIds ids;
      f.Require(index.Build(*file.sink, file.binding) == pg::AllocationWriteError::none, at + ": the index is built before the fault is armed");
      FaultSink sink(*file.sink);
      c.arm(sink);
      pg::NativeFilespaceGrower grower(gr::MakeGrowthEnvironment(file, &sink, nullptr, &index, &ids));
      const auto r = grower.Grow(Req(ids, file, N), {});
      f.Require(r.error == c.expect, at + ": refused with " + pg::GrowthErrorName(c.expect) + " (got " + pg::GrowthErrorName(r.error) + ")");
      f.Require(r.uncertain_effect == c.uncertain, at + ": uncertain_effect is " + (c.uncertain ? "true" : "false") + " exactly where a write may have landed");
      seen_codes.insert(pg::GrowthErrorCode(r.error));
      const bool stale_possible = c.expected_total == 0;
      const u64 total_now = gr::RawPageZero(p, S) ? gr::RawPageZero(p, S)->total_pages : 0;
      f.Require(c.expected_total ? total_now == c.expected_total : (total_now == T0 || total_now == T0 + N), at + ": page zero declares the old total" + std::string(stale_possible ? " or the new one (the commit may have landed)" : ""));
      if (stale_possible && total_now == T0 + N) {
        // the file committed but the call could not confirm it: the stale in-memory index is refused until it is re-derived from the file
        FaultSink clean(*file.sink);
        pg::NativeFilespaceGrower retry(gr::MakeGrowthEnvironment(file, &clean, nullptr, &index, &ids));
        const auto stale = retry.Grow(Req(ids, file, 2), {});
        f.Require(stale.error == GE::index_stale && std::string(pg::GrowthErrorCode(stale.error)) == "STORAGE.GROWTH.INDEX_STALE", at + ": after an uncertain commit the stale index is refused: " + pg::GrowthErrorCode(stale.error));
        index.Reset();
        f.Require(index.Build(*file.sink, file.binding) == pg::AllocationWriteError::none, at + ": the index is re-derived from the file");
        const auto fixed = retry.Grow(Req(ids, file, 2), {});
        f.Require(fixed.ok(), at + ": growth works again after the re-derivation: " + pg::GrowthErrorCode(fixed.error));
      }
      file.Close();
      const auto z = gr::RawPageZero(p, S);
      Valid(f, at, p, z ? z->total_pages : 0);
      fs::remove(p);
    }
    f.Require(seen_codes.size() >= 10, "D.5 the injected failures produced " + std::to_string(seen_codes.size()) + " distinct codes");
    rep.Report("D.5 a failure at every I/O call: its own code, the file stays valid", f);
  }
  {  // D.6 codes
    st::ProofFinding f;
    std::set<std::string> codes;
    std::size_t values = 0;
    bool all_prefixed = true, none_empty = true;
    for (unsigned i = 1; i < 255; ++i) {
      const auto e = static_cast<GE>(i);
      if (std::string(pg::GrowthErrorName(e)) == "unknown") break;
      ++values;
      const std::string code = pg::GrowthErrorCode(e);
      none_empty = none_empty && !code.empty();
      all_prefixed = all_prefixed && code.rfind("STORAGE.GROWTH.", 0) == 0;
      codes.insert(code);
    }
    f.Require(values >= 30 && codes.size() == values, "D.6 every one of the " + std::to_string(values) + " refusals has its own code (" + std::to_string(codes.size()) + " distinct)");
    f.Require(none_empty && all_prefixed, "D.6 every code is a non-empty STORAGE.GROWTH.* name");
    f.Require(std::string(pg::GrowthErrorCode(GE::retry_conflict)) == "STORAGE.GROWTH.RETRY_CONFLICT", "D.6 the catalogued STORAGE.GROWTH.RETRY_CONFLICT is the one used");
    f.Require(std::string(pg::GrowthErrorCode(GE::none)).empty(), "D.6 success has no code");
    rep.Report("D.6 distinct codes", f);
  }
  for (const auto& p : work) {
    std::error_code ec;
    fs::remove(p, ec);
  }
  return rep.Finish("r0_growth_diskfull", S, fixture);
}
