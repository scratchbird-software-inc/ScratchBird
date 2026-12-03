// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R0_GROWTH_EXTEND_SEAM (tests.md K1 and section 2 mechanics; growth step S1).
//
// CarefulWriteSink::ExtendTo, the file-extension seam of a growth operation, at page size S. The hosted writer's refusals (read_handle_live,
// profile_mismatch, filespace_absent, extent_outside_file, the effects counters) are proven in native_hosted_transaction_writer_test (it owns the
// custody scaffolding); THIS proof covers the sinks, on a COPY of a production-created database that is removed at the end:
//   K.1 the base class default is a typed "unsupported" (a sink that cannot extend says so);
//   K.2 FileDeviceCarefulWriteSink extends with a native reservation: size_after equals the target exactly (stat), the reservation succeeded, no
//       logical extension, the new bytes are zero and every old byte is unchanged;
//   K.3 no-op at the same size, shrink refused (never shrinks), zero refused, a size beyond the platform extent refused before any I/O, a read-only
//       device refused;
//   K.4 disk-full surfaces from the RESERVATION, before any map or page write: a real kernel refusal (a child with RLIMIT_FSIZE) maps to
//       reservation_file_too_large, and link-time wraps of posix_fallocate (as native_page_zero_growth_body_gate wraps pread/pwrite) map ENOSPC to
//       reservation_no_space and EDQUOT to reservation_quota_exceeded with the file size unchanged; EOPNOTSUPP makes a logical extension that
//       require_native REFUSES (reservation_unsupported, the longer size is reported) and allow_logical accepts (logical_extension_used);
//   K.5 the fork+_exit sinks count an extension as a write (a crash lands before or right after it) and TornWriteSink tears it at the half-way size;
//   K.6 the unsynced-subset sink: for every crash point of a three-node dependency plan and every subset of the unsynced writes, the surviving file
//       is a dependency-closed prefix (barrier discipline); a plan WITHOUT the edges is shown to be violated by some subset (the tool can fail);
//       ExtendTo passes through and is counted.
// MODEL LIMITS (tests.md section 1): the fork sinks model process death only; the unsynced-subset sink models dropped/reordered unsynced writes but
// not a device that lies about a completed flush; disk-full is exercised through RLIMIT_FSIZE and wraps, not a real full filesystem.
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"
#include "../support/careful_write_crash_sink.hpp"
#include "../support/careful_write_unsynced_sink.hpp"

#include <sys/resource.h>
#include <sys/wait.h>

#include <csignal>
#include <cerrno>
#include <filesystem>

extern "C" int __real_posix_fallocate(int, off_t, off_t);
extern "C" int __real_posix_fallocate64(int, off_t, off_t);
namespace {
int g_fallocate_mode = 0;  // 0 real, 1 ENOSPC, 2 EDQUOT, 3 EOPNOTSUPP
}
extern "C" int __wrap_posix_fallocate(int fd, off_t offset, off_t length) {
  switch (g_fallocate_mode) {
    case 1: return ENOSPC;
    case 2: return EDQUOT;
    case 3: return EOPNOTSUPP;
    default: return __real_posix_fallocate(fd, offset, length);
  }
}
extern "C" int __wrap_posix_fallocate64(int fd, off_t offset, off_t length) {
  switch (g_fallocate_mode) {
    case 1: return ENOSPC;
    case 2: return EDQUOT;
    case 3: return EOPNOTSUPP;
    default: return __real_posix_fallocate64(fd, offset, length);
  }
}

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
namespace fs = std::filesystem;
using gr::u64;
using u32 = std::uint32_t;
using XE = d::CarefulExtendError;
using XR = d::CarefulExtendReservation;

// A sink that does not override ExtendTo.
class PlainSink final : public d::CarefulWriteSink {
 public:
  d::BoundedIoResult WriteAt(u64, std::span<const scratchbird::core::platform::byte>) override { return {}; }
  d::BoundedIoResult ReadAt(u64, std::span<scratchbird::core::platform::byte>) override { return {}; }
  d::BoundedIoResult Sync() override { return {}; }
  bool forced_ordered() const noexcept override { return false; }
};

// Fails the n-th Sync (1-based) of the wrapped sink without flushing: models stopping a plan at a barrier.
class FailNthSync final : public d::CarefulWriteSink {
 public:
  FailNthSync(st::UnsyncedSubsetSink& inner, u32 n) : inner_(inner), n_(n) {}
  d::BoundedIoResult WriteAt(u64 o, std::span<const scratchbird::core::platform::byte> b) override { return inner_.WriteAt(o, b); }
  d::BoundedIoResult ReadAt(u64 o, std::span<scratchbird::core::platform::byte> b) override { return inner_.ReadAt(o, b); }
  d::BoundedIoResult Sync() override {
    if (++calls_ == n_) {
      d::BoundedIoResult r;
      r.error = d::BoundedIoError::native_failure;
      return r;
    }
    return inner_.Sync();
  }
  bool forced_ordered() const noexcept override { return false; }

 private:
  st::UnsyncedSubsetSink& inner_;
  u32 n_, calls_ = 0;
};

// Runs `body` in a forked child; returns the exit status (or 255 on a signal).
template <class F>
int InChild(F&& body) {
  const pid_t pid = ::fork();
  if (pid == 0) {
    ::_exit(body());
  }
  int status = 0;
  ::waitpid(pid, &status, 0);
  return WIFEXITED(status) ? WEXITSTATUS(status) : 255;
}
}  // namespace

int main(int argc, char** argv) {
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r0_growth_extend_seam page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r0_growth_extend_seam");
  const auto created = fixture.Create(gr::SmallTotal(S));
  if (!created.ok) {
    std::printf("K.0 FAIL create refused: %s %s\nPROOF_RED page_size=%u\n", created.code.c_str(), created.detail.c_str(), S);
    return 1;
  }
  std::vector<fs::path> copies;
  int copy_no = 0;
  const auto fresh_copy = [&] {
    const auto p = fixture.CopyDatabaseTo("extend_copy_" + std::to_string(++copy_no) + ".bin");
    copies.push_back(p);
    return p;
  };
  const auto open_rw = [&](const fs::path& p, d::FileDevice& dev, bool rw = true) {
    return dev.Open(p.string(), rw ? d::FileOpenMode::open_existing : d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok();
  };
  {  // K.1
    st::ProofFinding f;
    PlainSink plain;
    const auto r = plain.ExtendTo(S * 4ull, XR::require_native);
    f.Require(r.error == XE::unsupported && !r.ok(), "K.1 the base class refuses an extension as 'unsupported'");
    rep.Report("K.1 the default is a typed unsupported", f);
  }
  {  // K.2 / K.3
    st::ProofFinding f;
    const auto p = fresh_copy();
    const u64 size0 = gr::FileLength(p);
    gr::Bytes old_bytes;
    gr::PRead(p, 0, old_bytes, size0 > (1u << 20) ? (1u << 20) : size0);
    {
      d::FileDevice dev;
      f.Require(open_rw(p, dev), "K.2 the copy opens read-write");
      d::FileDeviceCarefulWriteSink sink(dev);
      const u64 target = size0 + 7ull * S;
      const auto r = sink.ExtendTo(target, XR::require_native);
      f.Require(r.ok(), std::string("K.2 extend by 7 pages succeeds: ") + d::CarefulExtendErrorName(r.error));
      f.Require(r.size_before == size0 && r.size_after == target && gr::FileLength(p) == target, "K.2 size_before/size_after report the observed sizes and stat agrees");
      f.Require(r.native_reservation_attempted && r.native_reservation_succeeded && !r.logical_extension_used && r.native_error == 0, "K.2 a native reservation was made, no logical extension");
      gr::Bytes tail;
      f.Require(gr::PRead(p, size0, tail, 7ull * S) && std::all_of(tail.begin(), tail.end(), [](unsigned char b) { return b == 0; }), "K.2 the 7 new pages read back as zero");
      gr::Bytes again;
      gr::PRead(p, 0, again, old_bytes.size());
      f.Require(again == old_bytes, "K.2 every old byte is unchanged");
      const auto same = sink.ExtendTo(target, XR::require_native);
      f.Require(same.ok() && same.size_before == target && same.size_after == target && !same.native_reservation_attempted, "K.3 extending to the current size is a no-op success with no reservation call");
      const auto shrink = sink.ExtendTo(target - S, XR::require_native);
      f.Require(shrink.error == XE::shrink_refused && gr::FileLength(p) == target && shrink.size_before == target, "K.3 a smaller size is refused (never shrinks) and the file is unchanged");
      f.Require(sink.ExtendTo(0, XR::require_native).error == XE::invalid_request, "K.3 size 0 refused");
      const auto huge = sink.ExtendTo(static_cast<u64>(INT64_MAX) + 1, XR::require_native);
      f.Require(huge.error == XE::size_overflow && gr::FileLength(p) == target, "K.3 a size beyond the platform extent is refused before any I/O");
    }
    {
      d::FileDevice dev;
      f.Require(open_rw(p, dev, false), "K.3 the copy opens read-only");
      d::FileDeviceCarefulWriteSink sink(dev);
      f.Require(sink.ExtendTo(gr::FileLength(p) + S, XR::require_native).error == XE::read_only, "K.3 a read-only device refuses");
    }
    rep.Report("K.2/K.3 FileDevice sink: reservation, bookkeeping and refusals", f);
  }
  {  // K.4 disk full
    st::ProofFinding f;
    {  // real kernel refusal: RLIMIT_FSIZE in a child
      const auto p = fresh_copy();
      const u64 size0 = gr::FileLength(p);
      const int code = InChild([&] {
        struct rlimit lim {};
        lim.rlim_cur = lim.rlim_max = size0 + 2ull * S;
        if (::setrlimit(RLIMIT_FSIZE, &lim) != 0) return 90;
        std::signal(SIGXFSZ, SIG_IGN);
        d::FileDevice dev;
        if (!dev.Open(p.string(), d::FileOpenMode::open_existing, d::DatabaseFileOwnership::native_data_file).ok()) return 91;
        d::FileDeviceCarefulWriteSink sink(dev);
        const auto r = sink.ExtendTo(size0 + 10ull * S, XR::require_native);
        if (r.error != XE::reservation_file_too_large) return 10 + static_cast<int>(r.error);
        if (r.native_error != EFBIG) return 92;
        if (r.size_after > size0 + 2ull * S) return 93;
        return 0;
      });
      f.Require(code == 0, "K.4 a real kernel refusal (RLIMIT_FSIZE, child) maps to reservation_file_too_large with EFBIG and never exceeds the limit (child code " + std::to_string(code) + ")");
      f.Require(gr::FileLength(p) <= size0 + 2ull * S, "K.4 the file never grew beyond the limit");
    }
    for (const int mode : {1, 2}) {
      const auto p = fresh_copy();
      const u64 size0 = gr::FileLength(p);
      d::FileDevice dev;
      f.Require(open_rw(p, dev), "K.4 wrap case opens");
      d::FileDeviceCarefulWriteSink sink(dev);
      g_fallocate_mode = mode;
      const auto r = sink.ExtendTo(size0 + 5ull * S, XR::require_native);
      g_fallocate_mode = 0;
      f.Require(r.error == (mode == 1 ? XE::reservation_no_space : XE::reservation_quota_exceeded) && r.native_error == (mode == 1 ? ENOSPC : EDQUOT),
                std::string("K.4 ") + (mode == 1 ? "ENOSPC" : "EDQUOT") + " maps to its own cause: " + d::CarefulExtendErrorName(r.error));
      f.Require(gr::FileLength(p) == size0 && !r.native_reservation_succeeded, "K.4 the file is unchanged when the reservation is refused");
    }
    {  // EOPNOTSUPP: logical-only platform
      const auto p = fresh_copy();
      const u64 size0 = gr::FileLength(p);
      d::FileDevice dev;
      f.Require(open_rw(p, dev), "K.4 logical case opens");
      d::FileDeviceCarefulWriteSink sink(dev);
      g_fallocate_mode = 3;
      const auto req = sink.ExtendTo(size0 + 4ull * S, XR::require_native);
      f.Require(req.error == XE::reservation_unsupported && req.logical_extension_used && req.size_after == size0 + 4ull * S && gr::FileLength(p) == size0 + 4ull * S,
                std::string("K.4 require_native refuses a logical-only platform and REPORTS the longer file: ") + d::CarefulExtendErrorName(req.error));
      const auto allow = sink.ExtendTo(size0 + 6ull * S, XR::allow_logical);
      g_fallocate_mode = 0;
      f.Require(allow.ok() && allow.logical_extension_used && !allow.native_reservation_succeeded && gr::FileLength(p) == size0 + 6ull * S, "K.4 allow_logical accepts it and flags logical_extension_used");
    }
    rep.Report("K.4 disk-full and platform limits surface from the reservation", f);
  }
  {  // K.5 fork sinks
    st::ProofFinding f;
    const auto p = fresh_copy();
    const u64 size0 = gr::FileLength(p);
    const auto crash = [&](u32 limit) {
      return InChild([&] {
        d::FileDevice dev;
        if (!dev.Open(p.string(), d::FileOpenMode::open_existing, d::DatabaseFileOwnership::native_data_file).ok()) return 91;
        d::FileDeviceCarefulWriteSink inner(dev);
        st::CrashAfterWritesSink sink(inner, limit, 77);
        (void)sink.ExtendTo(size0 + 3ull * S, XR::require_native);
        return 0;  // not reached when the limit is hit
      });
    };
    f.Require(crash(0) == 77 && gr::FileLength(p) == size0, "K.5 CrashAfterWritesSink(limit 0) dies BEFORE the extension: size unchanged");
    f.Require(crash(1) == 77 && gr::FileLength(p) == size0 + 3ull * S, "K.5 CrashAfterWritesSink(limit 1) dies right AFTER the extension: the file is longer (no page zero change)");
    const auto q = fresh_copy();
    const u64 qsize = gr::FileLength(q);
    const int torn = InChild([&] {
      d::FileDevice dev;
      if (!dev.Open(q.string(), d::FileOpenMode::open_existing, d::DatabaseFileOwnership::native_data_file).ok()) return 91;
      d::FileDeviceCarefulWriteSink inner(dev);
      st::TornWriteSink sink(inner, 1, 78);
      (void)sink.ExtendTo(qsize + 4ull * S, XR::require_native);
      return 0;
    });
    f.Require(torn == 78 && gr::FileLength(q) == qsize + 2ull * S, "K.5 TornWriteSink tears the extension at the half-way size");
    // page zero's declared total is unchanged by every crash (an extension is not a commit). The ordinary read refuses a longer file until
    // step S5 (design Q1 = R2), so the read-only RECOVERY observation (which reports longer/shorter) is used.
    const auto opened = fixture.Open();
    f.Require(opened.ok, "K.5 the original database opens: " + opened.code);
    if (opened.ok) {
      d::FileDevice dev;
      f.Require(open_rw(p, dev, false), "K.5 the crashed copy opens read-only");
      const d::FilespaceBootstrapBinding binding{opened.page_zero->bootstrap.database_uuid, opened.page_zero->bootstrap.filespace_uuid,
                                                 opened.page_zero->bootstrap.page_size_profile_uuid};
      const auto seen = d::ObserveFilespacePageZeroForRecoveryFromOpenDevice(dev, binding);
      f.Require(seen.ok() && seen.record->total_pages == gr::SmallTotal(S) && seen.relation == d::FilespaceExtentRelation::longer,
                "K.5 page zero still declares the old total after the crash and the observation reports the file as LONGER (an unaccounted tail)");
    }
    rep.Report("K.5 fork+_exit sinks count and tear the extension", f);
  }
  {  // K.6 unsynced-subset sink
    st::ProofFinding f;
    const fs::path scratch = fixture.directory() / "scratch_unsynced.bin";
    const u32 P = S;
    const auto make_scratch = [&] {
      d::FileDevice dev;
      if (!dev.Open(scratch.string(), d::FileOpenMode::create_or_truncate, d::DatabaseFileOwnership::native_data_file).ok()) return false;
      d::FileDeviceCarefulWriteSink sink(dev);
      const bool ok = sink.ExtendTo(8ull * P, XR::require_native).ok() && sink.Sync().ok();
      (void)dev.Close();
      return ok;
    };
    f.Require(make_scratch(), "K.6 a scratch file of 8 pages");
    const auto page_is = [&](const gr::Bytes& file, unsigned page, unsigned char value) {
      return std::all_of(file.begin() + page * P, file.begin() + (page + 1) * P, [&](unsigned char b) { return b == value; });
    };
    // Returns the number of crash states examined and whether every one was dependency-closed (page k+1 present implies page k present).
    const auto sweep = [&](bool with_edges, u64& states, bool& closed) {
      states = 0;
      closed = true;
      const gr::Bytes baseline = [&] {
        gr::Bytes b;
        gr::PRead(scratch, 0, b, 8ull * P);
        return b;
      }();
      for (u32 stop = 1; stop <= 5; ++stop) {  // stop the plan at the n-th Sync (and past the end)
        // fresh baseline file
        {
          const int fd = ::open(scratch.c_str(), O_WRONLY | O_CLOEXEC);
          (void)::pwrite(fd, baseline.data(), baseline.size(), 0);
          ::close(fd);
        }
        d::FileDevice dev;
        if (!dev.Open(scratch.string(), d::FileOpenMode::open_existing, d::DatabaseFileOwnership::native_data_file).ok()) {
          closed = false;
          return;
        }
        d::FileDeviceCarefulWriteSink inner(dev);
        st::UnsyncedSubsetSink unsynced(inner);
        FailNthSync failing(unsynced, stop);
        std::vector<scratchbird::core::platform::byte> a(P, 0xA1), b(P, 0xB2), c(P, 0xC3);
        d::CarefulWritePlan plan;
        const auto na = plan.Add(1ull * P, a), nb = plan.Add(2ull * P, b), nc = plan.Add(3ull * P, c);
        if (with_edges) {
          (void)plan.Before(na.node, nb.node);
          (void)plan.Before(nb.node, nc.node);
        }
        (void)plan.Execute(failing, d::CarefulWriteBarrierPolicy::sync_every_dependency);
        const auto pending = unsynced.pending();
        const gr::Bytes after_sync = [&] {
          gr::Bytes x;
          gr::PRead(scratch, 0, x, 8ull * P);
          return x;
        }();
        const std::size_t n = pending.size();
        for (u64 mask = 0; mask < (1ull << n); ++mask) {
          // restore the state at the last successful sync, then apply the subset
          {
            const int fd = ::open(scratch.c_str(), O_WRONLY | O_CLOEXEC);
            (void)::pwrite(fd, after_sync.data(), after_sync.size(), 0);
            ::close(fd);
          }
          std::vector<std::size_t> subset;
          for (std::size_t i = 0; i < n; ++i)
            if (mask & (1ull << i)) subset.push_back(i);
          // a fresh unsynced sink over the same file applies exactly this subset
          st::UnsyncedSubsetSink replay(inner);
          for (const auto& w : pending) (void)replay.WriteAt(w.offset, w.bytes);
          replay.Crash(subset);
          gr::Bytes file;
          gr::PRead(scratch, 0, file, 8ull * P);
          ++states;
          const bool has1 = page_is(file, 1, 0xA1), has2 = page_is(file, 2, 0xB2), has3 = page_is(file, 3, 0xC3);
          if ((has2 && !has1) || (has3 && !has2)) closed = false;
        }
        (void)dev.Close();
      }
    };
    u64 states = 0;
    bool closed = true;
    sweep(true, states, closed);
    f.Require(closed, "K.6 with the dependency edges and a sync before each dependent write, EVERY subset of the unsynced writes at every crash point leaves a dependency-closed prefix");
    f.Note("K.6 with edges: " + std::to_string(states) + " crash states examined");
    f.Require(make_scratch(), "K.6 the scratch file is reset to zero for the control run");
    u64 free_states = 0;
    bool free_closed = true;
    sweep(false, free_states, free_closed);
    f.Require(!free_closed, "K.6 negative control: the same plan WITHOUT edges is violated by some subset (the sink can detect a missing barrier)");
    // the extend node passes through and is counted
    {
      const auto q = fresh_copy();
      d::FileDevice dev;
      f.Require(open_rw(q, dev), "K.6 extend case opens");
      d::FileDeviceCarefulWriteSink inner(dev);
      st::UnsyncedSubsetSink unsynced(inner);
      const u64 size0 = gr::FileLength(q);
      const auto r = unsynced.ExtendTo(size0 + 2ull * S, XR::require_native);
      f.Require(r.ok() && unsynced.extends() == 1 && gr::FileLength(q) == size0 + 2ull * S, "K.6 ExtendTo passes through at once and is counted");
    }
    std::error_code e;
    fs::remove(scratch, e);
    rep.Report("K.6 unsynced-subset sink: barrier discipline of a dependent plan", f);
  }
  for (const auto& p : copies) {
    std::error_code e;
    fs::remove(p, e);
  }
  return rep.Finish("r0_growth_extend_seam", S, fixture);
}
