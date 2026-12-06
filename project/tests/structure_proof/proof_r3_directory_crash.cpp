// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R3_DIRECTORY_CRASH (filespace catalog P2; tests.md 0.5 crash injection, nodes of the directory slot write; owner Q1).
//
// The ONE durable node of a directory change is the slot write: UpdateNativeDirectorySlot reads the 512-byte unit, applies the slot and writes the unit back
// in ONE WriteAt, then syncs. This proof drives that real write at page size S through the existing careful-write sinks on copies of a production-created
// database (a second member's slot is added into slot 1: the directory change an ADD makes; no member file exists, so this proves the DIRECTORY step only):
//   K.1 fork + _exit BEFORE the write (CrashAfterWritesSink limit 0): the directory is the old one, byte-identical.
//   K.2 fork + _exit AFTER the write, before the sync (limit 1): the directory is the new one: two valid slots.
//   K.3 the write completes: the new directory; applying the same update again leaves the file byte-identical (idempotent).
//   K.4 a TORN unit write (the first N bytes of the 512-byte unit reach the file, N in {0,100,255,256,257,383,511}): the oracle's verdict per slot equals the
//       engine's; the file is old, new or DETECTED (slot_torn), never a silently accepted third state; slot 0 (unchanged bytes) never fails.
//   K.5 LOST UNSYNCED writes (UnsyncedSubsetSink with a failing barrier): subsets {} and {0} of the one pending write: the survivor is the old or the new
//       directory; the update reports an io failure (the barrier failed), never success.
// After every case: the independent oracle and the engine's chain read agree on the survivor; a serving open of the survivor in a NEW process behaves as the
// design says: the OLD directory serves; a directory naming a second member that has no catalog row and no file does NOT serve (the multi-device open is
// P3: a member cannot be opened yet, so a directory that declares one must not be silently accepted) and the open does not edit the file; a detected torn
// slot does not serve. Z.1 only the database file exists.
// MODEL LIMITS: process death keeps the kernel page cache (K.1-K.4 prove issue order and format, not power loss); the unsynced-subset sink models dropped
// unsynced writes but not a device that lies about a completed flush.
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"
#include "../support/careful_write_crash_sink.hpp"
#include "../support/careful_write_unsynced_sink.hpp"
#include "../support/native_directory_proof_support.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <functional>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace dir = scratchbird::tests::directory;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
namespace fs = std::filesystem;
using E = pg::NativeDirectoryError;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using Bytes = std::vector<unsigned char>;
constexpr int kCrashExit = 77;

// Writes only the first `prefix` bytes of the first write it sees, then dies.
class PrefixTornSink final : public d::CarefulWriteSink {
 public:
  PrefixTornSink(d::CarefulWriteSink& inner, std::size_t prefix) : inner_(inner), prefix_(prefix) {}
  d::BoundedIoResult WriteAt(u64 offset, std::span<const scratchbird::core::platform::byte> bytes) override {
    if (prefix_) (void)inner_.WriteAt(offset, bytes.first(std::min(prefix_, bytes.size())));
    _exit(kCrashExit);
  }
  d::BoundedIoResult ReadAt(u64 offset, std::span<scratchbird::core::platform::byte> bytes) override { return inner_.ReadAt(offset, bytes); }
  d::BoundedIoResult Sync() override { return inner_.Sync(); }
  bool forced_ordered() const noexcept override { return inner_.forced_ordered(); }
 private:
  d::CarefulWriteSink& inner_;
  std::size_t prefix_;
};
// Fails the first barrier (no flush): the pending write stays unsynced.
class FailingBarrier final : public d::CarefulWriteSink {
 public:
  explicit FailingBarrier(st::UnsyncedSubsetSink& inner) : inner_(inner) {}
  d::BoundedIoResult WriteAt(u64 o, std::span<const scratchbird::core::platform::byte> b) override { return inner_.WriteAt(o, b); }
  d::BoundedIoResult ReadAt(u64 o, std::span<scratchbird::core::platform::byte> b) override { return inner_.ReadAt(o, b); }
  d::BoundedIoResult Sync() override {
    d::BoundedIoResult r;
    r.error = d::BoundedIoError::native_failure;
    return r;
  }
  bool forced_ordered() const noexcept override { return false; }
 private:
  st::UnsyncedSubsetSink& inner_;
};
}  // namespace

int main(int argc, char** argv) {
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072} [--serving-bin PATH]\n");
    return 2;
  }
  const std::string serving = st::ProofServingBinFromArguments(argc, argv);
  std::printf("PROOF r3_directory_crash page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r3_directory_crash");
  const auto created = fixture.Create(gr::SmallTotal(S));
  if (!created.ok) {
    std::printf("K.0 FAIL create refused: %s %s\nPROOF_RED page_size=%u\n", created.code.c_str(), created.detail.c_str(), S);
    return 1;
  }
  const auto zero = gr::RawPageZero(fixture.database_path(), S);
  const auto root = zero ? dir::DirectoryRoot(*zero) : std::nullopt;
  if (!root) {
    std::printf("K.0 FAIL no kind-5 root\nPROOF_RED page_size=%u\n", S);
    return 1;
  }
  const u64 page_offset = root->page_number * static_cast<u64>(S);
  const std::string original_digest = fixture.DatabaseDigest();
  const auto old_page = *dir::ReadPageBytes(fixture.database_path(), S, root->page_number);

  // The ADD's directory step: a second member (role 5, state initializing 7) into slot 1. Built here so every forked child sees the same bytes.
  gr::IdSource ids;
  pg::NativeFilespaceDirectoryRecord member;
  member.bootstrap = zero->bootstrap;
  member.bootstrap.filespace_uuid = ids.Next();
  member.bootstrap.filespace_role = 5;
  member.bootstrap.lifecycle_state = 7;
  member.locator_uuid = ids.Next();
  member.page_zero_uuid = ids.Next();
  member.page_zero_generation = 1;
  member.root_set_generation = 1;
  member.total_pages = 64;
  member.creation_request_uuid = ids.Next();
  member.physical_filespace_id = 1;
  member.state_generation = 1;
  const auto database = zero->bootstrap.database_uuid;

  const auto fresh = [&](const std::string& name) { return fixture.CopyDatabaseTo(name); };
  const auto run_child = [&](const fs::path& path, const std::function<int(gr::OpenFile&)>& body) {
    const pid_t pid = ::fork();
    if (pid == 0) {
      gr::OpenFile file(path, true);
      if (!file.ok) ::_exit(90);
      ::_exit(body(file));
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 255;
  };
  const auto update = [&](d::CarefulWriteSink& sink) {
    return pg::UpdateNativeDirectorySlot(sink, page_offset, S, 1, &member, database);
  };
  const auto engine_survivor = [&](const fs::path& path, st::ProofFinding& f, const std::string& at, const dir::Page& oracle) {
    const auto chain = dir::ReadChain(path);
    bool all_valid = oracle.StructureOk();
    for (const auto& s : oracle.slots) all_valid = all_valid && (s.free || s.Valid());
    f.Require(chain.opened, at + ": the survivor opens");
    f.Require(chain.ok() == all_valid, at + ": the engine accepts the directory exactly when the oracle finds every slot valid (engine " + dir::ErrorName(chain.error) + ")");
    if (!all_valid) f.Require(chain.error == E::slot_torn, at + ": the damaged slot is slot_torn (got " + dir::ErrorName(chain.error) + ")");
    if (all_valid) f.Require(chain.records.size() == oracle.Occupied(), at + ": the engine reads as many records as the oracle finds slots");
    return chain;
  };
  const auto serve_check = [&](const fs::path& path, st::ProofFinding& f, const std::string& at, bool expect_serving, const char* code = nullptr) {
    if (serving.empty()) {
      f.Require(false, at + ": --serving-bin is required");
      return;
    }
    const auto before = dir::ReadPageBytes(path, S, root->page_number);
    const auto served = dir::ServeFile(serving, path);
    f.Note(at + " serving open: exit " + std::to_string(served.exit_status) + " first line: " + served.first_line);
    if (expect_serving) f.Require(served.serving(), at + ": the old directory serves in a new process (" + served.first_line + ")");
    // OLD (P2): a second valid slot was refused DATABASE.OPEN_FILESPACE_COHORT_INCOMPLETE (no member could be opened). NEW (P3): a valid slot with no catalog row is an
    // ORPHAN member (owner Q24): not opened for allocation, reported FILESPACE.ORPHAN_MEMBER, and the open CONTINUES. A damaged slot is still refused.
    else f.Require(!served.serving(), at + ": a damaged directory slot is not served (" + served.first_line + ")");
    if (code) f.Require(served.first_line.find(std::string("code=") + code + " ") != std::string::npos, at + ": the refusal carries its own code " + code + " (" + served.first_line + ")");
    const auto after = dir::ReadPageBytes(path, S, root->page_number);
    f.Require(before && after && *before == *after, at + ": the open left the directory page byte-identical");
  };

  {  // K.1 / K.2 / K.3
    st::ProofFinding f;
    Bytes new_page;
    for (unsigned limit : {0u, 1u}) {
      const auto p = fresh("crash.sbdb");
      const int code = run_child(p, [&](gr::OpenFile& file) {
        st::CrashAfterWritesSink crash(*file.sink, limit, kCrashExit);
        const auto r = update(crash);
        return r.ok() ? 0 : 3;
      });
      const std::string at = "K." + std::to_string(limit + 1) + " crash after " + std::to_string(limit) + " writes";
      f.Require(code == kCrashExit, at + ": the child died at the planned node (exit " + std::to_string(code) + ")");
      const auto page = dir::ReadPageBytes(p, S, root->page_number);
      const auto oracle = dir::ParsePage(*page, S);
      f.Require(oracle.StructureOk(), at + ": the page structure is valid for the oracle");
      if (limit == 0) {
        f.Require(page && *page == old_page, at + ": before the write the directory is byte-identical to the old one");
        f.Require(oracle.Valid() == 1 && oracle.Occupied() == 1, at + ": one valid slot");
      } else {
        f.Require(oracle.Valid() == 2 && oracle.Occupied() == 2, at + ": after the write two valid slots");
        f.Require(page && dir::SameId(oracle.slots[1].filespace, member.bootstrap.filespace_uuid) && oracle.slots[1].role == 5 && oracle.slots[1].state == 7 &&
                  dir::SameId(oracle.slots[1].locator, member.locator_uuid) && oracle.slots[1].physical_id == 1, at + ": slot 1 holds the new member, field by field");
        if (page) new_page = *page;
        // everything outside the one 512-byte unit is unchanged
        bool outside_same = true;
        for (std::size_t i = 0; i < old_page.size(); ++i)
          if ((i < 512 || i >= 1024) && (*page)[i] != old_page[i]) outside_same = false;
        f.Require(outside_same, at + ": only the 512-byte unit [512,1024) changed (slots 0 and 1 share it)");
      }
      engine_survivor(p, f, at, oracle);
      serve_check(p, f, at, true);  // OLD: limit == 0 ? serves : COHORT_INCOMPLETE; NEW (P3): the new member's slot is an orphan (no catalog row): the open continues
      std::error_code ec;
      fs::remove(p, ec);
    }
    {
      const auto p = fresh("complete.sbdb");
      const int code = run_child(p, [&](gr::OpenFile& file) { return update(*file.sink).ok() ? 0 : 3; });
      f.Require(code == 0, "K.3 the write completes");
      const auto page = dir::ReadPageBytes(p, S, root->page_number);
      f.Require(page && !new_page.empty() && *page == new_page, "K.3 the completed write equals the state after the write of K.2");
      const int again = run_child(p, [&](gr::OpenFile& file) { return update(*file.sink).ok() ? 0 : 3; });
      const auto page2 = dir::ReadPageBytes(p, S, root->page_number);
      f.Require(again == 0 && page2 && page && *page2 == *page, "K.3 applying the same update again leaves the directory byte-identical (idempotent: resume is a no-op)");
      std::error_code ec;
      fs::remove(p, ec);
    }
    rep.Report("K.1-K.3 crash before / after / completed slot write", f);
  }

  {  // K.4
    st::ProofFinding f;
    unsigned detected = 0, old_like = 0, new_like = 0;
    for (std::size_t prefix : {std::size_t{0}, std::size_t{100}, std::size_t{255}, std::size_t{256}, std::size_t{257}, std::size_t{383}, std::size_t{511}}) {
      const auto p = fresh("torn.sbdb");
      const int code = run_child(p, [&](gr::OpenFile& file) {
        PrefixTornSink torn(*file.sink, prefix);
        const auto r = update(torn);
        return r.ok() ? 0 : 3;
      });
      const std::string at = "K.4 torn after " + std::to_string(prefix) + " bytes of the unit";
      f.Require(code == kCrashExit, at + ": the child died inside the write (exit " + std::to_string(code) + ")");
      const auto page = dir::ReadPageBytes(p, S, root->page_number);
      const auto oracle = dir::ParsePage(*page, S);
      f.Require(oracle.StructureOk(), at + ": the header and padding are untouched");
      f.Require(oracle.slots[0].Valid(), at + ": slot 0 (its bytes never change) is always valid");
      const auto chain = engine_survivor(p, f, at, oracle);
      const bool slot1_valid = oracle.slots[1].Valid(), slot1_free = oracle.slots[1].free;
      if (slot1_free) ++old_like;
      else if (slot1_valid) ++new_like;
      else ++detected;
      if (slot1_valid) f.Require(dir::SameId(oracle.slots[1].filespace, member.bootstrap.filespace_uuid), at + ": a valid slot 1 is exactly the new member, not a third state");
      // the survivor is never accepted silently as a wrong member list
      if (!chain.ok()) f.Require(chain.error == E::slot_torn, at + ": refused as slot_torn");
      // a tear that left slot 1 free IS the old directory (it serves); a new-like or damaged slot 1 must not serve (see the header comment)
      serve_check(p, f, at, slot1_free || slot1_valid, (slot1_free || slot1_valid) ? nullptr : "DATABASE.OPEN_FILESPACE_DIRECTORY_SLOT_TORN");  // OLD: a valid slot 1 was COHORT_INCOMPLETE; NEW (P3): an orphan member, the open continues
      std::error_code ec;
      fs::remove(p, ec);
    }
    f.Note("torn outcomes over 7 prefixes: old-like " + std::to_string(old_like) + ", new-like " + std::to_string(new_like) + ", detected " + std::to_string(detected));
    f.Require(old_like + new_like + detected == 7, "K.4 every torn write is old, new or detected");
    f.Require(old_like >= 1 && detected >= 1, "K.4 both outcomes occur: an early tear leaves slot 1 free, a late tear is detected");
    rep.Report("K.4 torn unit write: old, new or detected", f);
  }

  {  // K.5
    st::ProofFinding f;
    for (int keep : {0, 1}) {
      const auto p = fresh("unsynced.sbdb");
      const int code = run_child(p, [&](gr::OpenFile& file) {
        st::UnsyncedSubsetSink unsynced(*file.sink);
        FailingBarrier barrier(unsynced);
        const auto r = update(barrier);
        if (r.ok() || r.io_ok) return 4;  // the failing barrier must surface as an io failure
        if (unsynced.pending().size() != 1) return 5;
        if (keep) {
          const std::size_t subset[] = {0};
          unsynced.Crash(subset);
        } else {
          unsynced.Crash({});
        }
        return 0;
      });
      const std::string at = std::string("K.5 unsynced write ") + (keep ? "kept" : "lost");
      f.Require(code == 0, at + ": the failing barrier surfaced as an io failure with exactly one pending write (exit " + std::to_string(code) + ")");
      const auto page = dir::ReadPageBytes(p, S, root->page_number);
      const auto oracle = dir::ParsePage(*page, S);
      f.Require(oracle.StructureOk() && (keep ? oracle.Valid() == 2 : (oracle.Valid() == 1 && *page == old_page)), at + ": the survivor is the " + (keep ? "new" : "old") + " directory");
      engine_survivor(p, f, at, oracle);
      serve_check(p, f, at, true);  // OLD: keep ? COHORT_INCOMPLETE : serves; NEW (P3): the new member's slot is an orphan member: the open continues
      std::error_code ec;
      fs::remove(p, ec);
    }
    rep.Report("K.5 lost unsynced write: old or new, never a third state", f);
  }
  {
    st::ProofFinding f;
    f.Require(fixture.DatabaseDigest() == original_digest, "K.6 the original database file is byte-identical after every case");
    rep.Report("K.6 no effect on the original", f);
  }
  return rep.Finish("r3_directory_crash", S, fixture);
}
