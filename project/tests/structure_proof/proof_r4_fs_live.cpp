// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_PROOF_R4_FS_LIVE (filespace catalog P4b: LIVE admission of a member added by ADD FILESPACE; owner 2026-12-11, decisions Q1-Q4 taken as
// the recommendations under the owner's standing "use your recommendations").
//
// On a PRODUCTION-created database at page size S, with the serving child sb_proof_r4_fs_add_child (one production open per process, the real agent frame):
//   L.1  the ADD completes with admission LIVE (2) in the same process; the worker's ONE transaction, state online.
//   L.2  BEFORE the ADD the member is not in the serving cohort; AFTER it, the cohort supplies it (read THROUGH the cohort by the production read-only query
//        ReadFilespaceMembers: its fixed-root lease, the member's allocation chain, its page-zero region read with its own profile): live, page size S,
//        total pages as requested, map pages and allocated pages > 0, and its page-zero SHA-256 equals the driver's INDEPENDENT hash of the file's bytes.
//   L.3  reads that walk page zero of EVERY cohort device work after the admission: the names snapshot and the committed filespace catalog (their device
//        bound grew with the cohort; the stream reader refuses a cohort larger than its bound), and the agent frame starts again over the grown cohort.
//   L.4  a session opened BEFORE the ADD commits its transaction after the admission; a session opened AFTER it does the same.
//   L.5  no durable effect: the member file and the root's directory page hash the same at the admission seam (after the commit, before the swap) and after
//        the step.
//   L.6  the same process: before the loop closes, a fresh descriptor cannot flock the member (the cohort holds it); the loop closes OK (the close receipts
//        cover N+1 members); after it, a fresh descriptor flocks the member.
//   L.7  a NEW process opens the database: normal, two members, the member admitted and supplied (live=0: supplied by the open).
//   L.8  raw oracle in this process (no engine code): the directory slot (online, page size, total pages), the member's page zero (database, filespace,
//        page size, total pages) and the declared files (AssertDeclaredFiles).
//   L.9  crash points: 5 (prepared: member open + staged, before the commit) reopens normal with the member NOT admitted and its file kept; 4 (committed,
//        not admitted) and 6 (after the swap) reopen with the member admitted.
//   L.10 deferred and refused causes: the member's flock held by another owner at the verified phase -> committed, admission 16 (DEFERRED_MEMBER_OWNERSHIP_
//        DENIED), not in the cohort, the reopen admits it; the file at the locator replaced at the verified phase -> VERIFY_FAILED detail 12, nothing
//        committed, the replacement NOT unlinked (owner Q2).
//   L.12 replay after a live admission: admission live.
//   L.13 ONE child adds six members, one per page size (every ordered pair (S, S2) for this S): each admitted live; names read after each; after all six
//        a login-material read of the L5 principal returns a VERDICT (the credential tier reads the 7-member cohort; an infrastructure cause is red), a
//        session commits and the committed catalog reads seven members; close + flock for all six; a NEW process opens seven members; raw page zero of
//        every member; AssertDeclaredFiles (seven files).
//   TIMING: every ADD's loop step and its admission work (reopen + PREPARE), in ns, printed as PROOF_TIMING lines for the report.
// Not covered here (recorded in the P4b report): L.11 (a forced end before the publish: nothing is opened or prepared, the reopen follows the T-live check;
// proven by proof_r4_fs_add C), and a governed-memory refusal of the admission's grant (no seam bounds that grant).
// Usage: --page-size S --child-bin PATH

#include "growth_proof_main.hpp"
#include "native_directory_proof_support.hpp"
#include "native_growth_test_support.hpp"

#include <openssl/sha.h>

#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include <sys/wait.h>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace dir = scratchbird::tests::directory;
namespace d = scratchbird::storage::disk;
namespace fs = std::filesystem;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

struct ChildRun {
  int status = -1;
  std::vector<std::string> lines;
};
ChildRun RunChild(const std::string& command) {
  ChildRun run;
  FILE* pipe = ::popen((command + " 2>&1").c_str(), "r");
  if (!pipe) return run;
  char buffer[4096];
  std::string pending;
  while (std::fgets(buffer, sizeof buffer, pipe)) {
    pending += buffer;
    std::size_t nl;
    while ((nl = pending.find('\n')) != std::string::npos) {
      run.lines.push_back(pending.substr(0, nl));
      pending.erase(0, nl + 1);
    }
  }
  if (!pending.empty()) run.lines.push_back(pending);
  const int rc = ::pclose(pipe);
  run.status = WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
  return run;
}
std::string Field(const std::string& line, const std::string& key) {
  const auto at = line.find(" " + key + "=");
  if (at == std::string::npos) return {};
  const auto start = at + key.size() + 2;
  const auto end = line.find(' ', start);
  return line.substr(start, end == std::string::npos ? std::string::npos : end - start);
}
std::vector<std::string> Lines(const ChildRun& run, const std::string& tag) {
  std::vector<std::string> out;
  for (const auto& l : run.lines)
    if (l.rfind("PROOF " + tag + " ", 0) == 0) out.push_back(l);
  return out;
}
std::string FindLine(const ChildRun& run, const std::string& tag) {
  const auto all = Lines(run, tag);
  return all.empty() ? std::string{} : all.front();
}
void Dump(st::ProofFinding& f, const ChildRun& run) {
  for (const auto& l : run.lines)
    if (l.rfind("PROOF ", 0) != 0) f.Note("child: " + l);
}
std::string Hex(const unsigned char* p, std::size_t n) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (std::size_t i = 0; i < n; ++i) { out.push_back(digits[p[i] >> 4]); out.push_back(digits[p[i] & 15]); }
  return out;
}
// The INDEPENDENT oracle of a member's page-zero region: the file's own bytes [0, region(S2)), hashed by OpenSSL (not the engine's hash code).
std::string RawPageZeroSha(const fs::path& file, u32 page_size) {
  gr::Bytes bytes;
  if (!gr::PRead(file, 0, bytes, d::FilespacePageZeroRegionBytes(page_size))) return "unreadable";
  unsigned char digest[SHA256_DIGEST_LENGTH];
  SHA256(bytes.data(), bytes.size(), digest);
  return Hex(digest, sizeof digest);
}
std::string IdHex(const scratchbird::core::platform::Uuid& u) { return Hex(u.bytes.data(), u.bytes.size()); }
// The member's fact line from a child's members listing.
std::string Fact(const ChildRun& run, const std::string& tag, const std::string& filespace) {
  for (const auto& l : Lines(run, tag + "_fact"))
    if (Field(l, "filespace") == filespace) return l;
  return {};
}
void Timing(const ChildRun& run, const std::string& tag, u32 S, u32 S2) {
  const auto t = FindLine(run, tag);
  std::printf("PROOF_TIMING root=%u member=%u step_ns=%s prepare_ns=%s\n", S, S2, Field(t, "step_ns").c_str(), Field(t, "prepare_ns").c_str());
}
const std::string kNil(32, '0');
}  // namespace

int main(int argc, char** argv) {
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072} --child-bin PATH\n");
    return 2;
  }
  std::string child_bin;
  for (int i = 1; i + 1 < argc; ++i)
    if (std::string(argv[i]) == "--child-bin") child_bin = argv[i + 1];
  std::printf("PROOF r4_fs_live page_size=%u%s\n", S, S == 4096 ? " (tentative size)" : "");
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r4_fs_live");
  const u64 T0 = 2 * gr::MemberTotal(S) + gr::NativeResourceContentPages(S);  // OLD 2 * SmallTotal(S) (2026-12-15: twice the old room plus ONE pack extent)
  const auto created = fixture.Create(T0);
  if (!created.ok) {
    std::printf("L.0 FAIL create refused: %s %s\n", created.code.c_str(), created.detail.c_str());
    return rep.Finish("r4_fs_live", S, fixture) | 1;
  }
  {
    st::ProofFinding head;
    head.Require(!child_bin.empty() && fs::exists(child_bin), "L.0 --child-bin names the serving child");
    rep.Report("L.0 inputs", head);
    if (!head.ok) return rep.Finish("r4_fs_live", S, fixture) | 1;
  }
  const unsigned role = 5;
  const u64 member_pages = gr::MemberTotal(S);  // OLD SmallTotal (2026-12-15: a member carries no pack; same figure)
  const auto add_cmd = [&](const std::string& path, const std::string& loc, u32 size, const std::string& mode) {
    return "'" + child_bin + "' add '" + path + "' " + loc + " " + std::to_string(role) + " " + std::to_string(member_pages) + " " + std::to_string(size) +
           " fcma " + mode;
  };
  const auto open_run = [&](const std::string& path, st::ProofFinding& f, const std::string& tag) {
    const auto run = RunChild("'" + child_bin + "' open '" + path + "'");
    Dump(f, run);
    f.Require(run.status == 0, tag + ": a NEW process opens the database (never refused): status " + std::to_string(run.status));
    f.Note(tag + " open: " + FindLine(run, "open"));
    for (const auto& l : Lines(run, "member")) f.Note(tag + " member: " + l);
    return run;
  };
  const auto member_line = [&](const ChildRun& run, const std::string& filespace) {
    for (const auto& l : Lines(run, "member"))
      if (Field(l, "filespace") == filespace) return l;
    return std::string{};
  };

  // ================================================================ L.1 - L.8, L.12: one live ADD
  {
    st::NativeProofFixture fx(S, "r4_fs_live_main");
    const auto made = fx.Create(T0);
    const std::string db = fx.database_path().string();
    const std::string loc = "member_live.sbfs";
    st::ProofFinding f1, f2, f3, f4, f5, f6, f12;
    f1.Require(made.ok, "L.1: the database is created: " + made.code);
    const auto run = RunChild(add_cmd(db, loc, S, "live"));
    Dump(f1, run);
    const auto add = FindLine(run, "add");
    f1.Note("add: " + add);
    f1.Require(run.status == 0, "L.1: the serving child ran clean: status " + std::to_string(run.status));
    f1.Require(Field(add, "code") == "FILESPACE.ADD_COMPLETED" && Field(add, "state") == "1",
               "L.1: the ADD completed, online: " + Field(add, "code") + " detail " + Field(add, "detail"));
    f1.Require(Field(add, "admission") == "2" && Field(add, "admission_detail") == "0",
               "L.1: admission LIVE (2), no detail (got " + Field(add, "admission") + "/" + Field(add, "admission_detail") + ")");
    f1.Require(Field(add, "transaction") != kNil, "L.1: the worker's ONE transaction");
    Timing(run, "timing", S, S);
    rep.Report("L.1 live admission", f1);
    const std::string filespace = Field(add, "filespace");
    // L.2
    const auto before = FindLine(run, "members_before");
    const auto after = FindLine(run, "members_after");
    f2.Note("before: " + before);
    f2.Note("after: " + after);
    f2.Require(Field(before, "error") == "0" && Field(before, "supplied") == "1" && Field(before, "unsupplied") == "0",
               "L.2: before the ADD the cohort supplies the root only, nothing unsupplied");
    f2.Require(Field(after, "error") == "0" && Field(after, "supplied") == "2" && Field(after, "unsupplied") == "0",
               "L.2: after the ADD the cohort supplies two members, nothing unsupplied");
    const auto fact = Fact(run, "members_after", filespace);
    f2.Note("fact: " + fact);
    f2.Require(!fact.empty() && Field(fact, "live") == "1" && Field(fact, "root") == "0" && Field(fact, "page_size") == std::to_string(S) &&
                   Field(fact, "total_pages") == std::to_string(member_pages),
               "L.2: the member is supplied LIVE at its own page size with the requested pages");
    f2.Require(!fact.empty() && Field(fact, "map_pages") != "0" && Field(fact, "allocated") != "0",
               "L.2: its allocation chain reads through the cohort (map pages " + Field(fact, "map_pages") + ", allocated " + Field(fact, "allocated") + ")");
    const auto raw_sha = RawPageZeroSha(fx.directory() / loc, S);
    f2.Require(!fact.empty() && Field(fact, "page_zero_sha256") == raw_sha,
               "L.2: its page-zero region read THROUGH the cohort equals the independent hash of the file's bytes (" + raw_sha + ")");
    rep.Report("L.2 readable through the cohort", f2);
    // L.3
    f3.Require(Field(FindLine(run, "names_after"), "error") == "0", "L.3: the names snapshot reads after the admission (error " +
                                                                        Field(FindLine(run, "names_after"), "error") + ")");
    const auto catalog = FindLine(run, "catalog_after");
    f3.Require(Field(catalog, "ok") == "1" && Field(catalog, "members") == "2", "L.3: the committed filespace catalog reads after the admission: " + catalog);
    const auto restart = FindLine(run, "l5_restart");
    f3.Require(Field(restart, "ok") == "1" && Field(restart, "pama_reconciled") == "1", "L.3: the agent frame starts again over the grown cohort: " + restart);
    rep.Report("L.3 reads over the grown cohort", f3);
    // L.4
    f4.Require(Field(FindLine(run, "session_before"), "ok") == "1" && Field(FindLine(run, "session_before_commit"), "ok") == "1",
               "L.4: a session opened before the ADD commits after the admission");
    f4.Require(Field(FindLine(run, "session_after"), "ok") == "1", "L.4: a session opened after the admission commits");
    rep.Report("L.4 sessions", f4);
    // L.5
    const auto nd = FindLine(run, "nodurable");
    f5.Require(Field(nd, "hook_ran") == "1" && Field(nd, "member_equal") == "1" && Field(nd, "directory_equal") == "1",
               "L.5: the admission wrote nothing (member file and directory page unchanged from the commit): " + nd);
    rep.Report("L.5 no durable effect", f5);
    // L.6
    const auto fb = FindLine(run, "flock_before_close"), fa = FindLine(run, "flock_after_close"), lc = FindLine(run, "loop_close");
    f6.Note(fb); f6.Note(lc); f6.Note(fa); f6.Note(FindLine(run, "flock_root_after_close"));
    f6.Require(Field(fb, "taken") == "0", "L.6: negative control: while serving, a fresh descriptor cannot flock the member");
    f6.Require(Field(lc, "ok") == "1", "L.6: the loop closes OK (no DATABASE.CLOSE_NATIVE_RUNTIME_REFUSED): " + lc);
    f6.Require(Field(fa, "taken") == "1", "L.6: after the close, a fresh descriptor flocks the member (the close released it)");
    rep.Report("L.6 close releases the member", f6);
    // L.12
    const auto replay = FindLine(run, "replay");
    f12.Require(Field(replay, "replayed") == "1" && Field(replay, "filespace") == filespace && Field(replay, "admission") == "2",
                "L.12: a replay after the live admission reports admission live: " + replay);
    rep.Report("L.12 replay", f12);
    // L.7
    {
      st::ProofFinding f;
      const auto o = open_run(db, f, "L.7");
      const auto open = FindLine(o, "open");
      f.Require(Field(open, "mode") == "normal" && Field(open, "members") == "2", "L.7: the reopen is normal with two members");
      const auto m = member_line(o, filespace);
      f.Require(!m.empty() && Field(m, "disposition") == "admit" && Field(m, "supplied") == "1", "L.7: the member is admitted and supplied: " + m);
      const auto ofact = Fact(o, "open_members", filespace);
      f.Require(!ofact.empty() && Field(ofact, "live") == "0" && Field(ofact, "page_zero_sha256") == raw_sha,
                "L.7: the reopened cohort supplies it (live=0) with the same page zero: " + ofact);
      f.Require(!ofact.empty() && Field(ofact, "map_pages") == Field(fact, "map_pages") && Field(ofact, "allocated") == Field(fact, "allocated"),
                "L.7: the open's cohort reads the same chain the live admission read");
      rep.Report("L.7 reopen", f);
    }
    // L.8 raw oracle
    {
      st::ProofFinding f;
      const auto zero = gr::RawPageZero(fx.database_path(), S);
      const auto root = zero ? dir::DirectoryRoot(*zero) : std::nullopt;
      const auto bytes = root ? dir::ReadPageBytes(fx.database_path(), S, root->page_number) : std::nullopt;
      f.Require(bytes.has_value(), "L.8: the directory page reads raw");
      bool slot_ok = false;
      if (bytes) {
        const auto page = dir::ParsePage(*bytes, S);
        f.Require(page.StructureOk(), "L.8: the directory page's structure is valid");
        for (const auto& s : page.slots)
          if (s.Valid() && Hex(s.filespace.data(), s.filespace.size()) == filespace)
            slot_ok = s.state == 1 && s.page_size == S && s.total_pages == member_pages && s.role == role;
      }
      f.Require(slot_ok, "L.8: the member's slot is valid, online, its page size, its pages and its role");
      const auto mz = gr::RawPageZero(fx.directory() / loc, S);
      f.Require(mz && IdHex(mz->bootstrap.filespace_uuid) == filespace && zero && mz->bootstrap.database_uuid == zero->bootstrap.database_uuid &&
                    mz->bootstrap.page_size_bytes == S && mz->total_pages == member_pages,
                "L.8: the member's page zero (raw) names this database, the member, its page size and its pages");
      rep.Report("L.8 raw oracle", f);
      std::map<std::string, st::NativeProofFixture::DeclaredFile> declared;
      declared[fx.database_file_name()] = {S, T0};
      declared[loc] = {S, member_pages};
      rep.Report("L.8 declared files", fx.AssertDeclaredFiles(declared));
    }
  }
  // ================================================================ L.9 crash points 5, 4, 6
  for (const int point : {5, 4, 6}) {
    st::ProofFinding f;
    const std::string tag = "L.9 crash " + std::to_string(point);
    st::NativeProofFixture fx(S, "r4_fs_live_crash" + std::to_string(point));
    f.Require(fx.Create(T0).ok, tag + ": created");
    const auto run = RunChild(add_cmd(fx.database_path().string(), "m.sbfs", S, "crash" + std::to_string(point)));
    f.Require(run.status == 86, tag + ": the child stopped at the crash point (status " + std::to_string(run.status) + ")");
    const auto o = open_run(fx.database_path().string(), f, tag);
    const auto open = FindLine(o, "open");
    bool admitted = false, catalog = false;
    for (const auto& l : Lines(o, "member"))
      if (Field(l, "root") == "0") {
        admitted = admitted || (Field(l, "disposition") == "admit" && Field(l, "supplied") == "1");
        catalog = catalog || Field(l, "catalog") == "1";
      }
    f.Require(Field(open, "mode") == "normal", tag + ": the reopen is normal (never refused)");
    if (point == 5) {
      f.Require(!admitted && !catalog, tag + ": prepared but not committed: no catalog row, the member is not admitted");
      f.Require(fs::exists(fx.directory() / "m.sbfs"), tag + ": the member file stays at the locator (an orphan; reclaim is not built)");
    } else {
      f.Require(admitted && catalog && Field(open, "members") == "2", tag + ": committed: the reopen admits the member");
      std::map<std::string, st::NativeProofFixture::DeclaredFile> declared;
      declared[fx.database_file_name()] = {S, T0};
      declared["m.sbfs"] = {S, member_pages};
      rep.Report(tag + " declared files", fx.AssertDeclaredFiles(declared));
    }
    rep.Report(tag, f);
  }
  // ================================================================ L.10 deferred ownership, refused identity
  {
    st::ProofFinding f;
    st::NativeProofFixture fx(S, "r4_fs_live_defer");
    f.Require(fx.Create(T0).ok, "L.10 ownership: created");
    const auto run = RunChild(add_cmd(fx.database_path().string(), "m.sbfs", S, "defer_ownership"));
    Dump(f, run);
    const auto add = FindLine(run, "add");
    f.Note(add);
    f.Note(FindLine(run, "held"));
    f.Require(run.status == 0 && Field(FindLine(run, "held"), "ok") == "1", "L.10 ownership: the child ran clean and held the member's flock");
    f.Require(Field(add, "code") == "FILESPACE.ADD_COMPLETED" && Field(add, "admission") == "16",
              "L.10 ownership: committed, admission 16 DEFERRED_MEMBER_OWNERSHIP_DENIED (got " + Field(add, "code") + " " + Field(add, "admission") + ")");
    const auto after = FindLine(run, "members_after");
    f.Require(Field(after, "supplied") == "1" && Field(after, "unsupplied") == "1", "L.10 ownership: not in the cohort, declared unsupplied: " + after);
    Timing(run, "timing", S, S);
    const auto o = open_run(fx.database_path().string(), f, "L.10 ownership");
    f.Require(Field(FindLine(o, "open"), "members") == "2" && Field(member_line(o, Field(add, "filespace")), "disposition") == "admit",
              "L.10 ownership: the next open admits the member");
    rep.Report("L.10 deferred ownership", f);
  }
  {
    st::ProofFinding f;
    st::NativeProofFixture fx(S, "r4_fs_live_identity");
    f.Require(fx.Create(T0).ok, "L.10 identity: created");
    const auto run = RunChild(add_cmd(fx.database_path().string(), "m.sbfs", S, "identity"));
    Dump(f, run);
    const auto add = FindLine(run, "add");
    f.Note(add);
    f.Note(FindLine(run, "replaced"));
    f.Require(run.status == 0 && Field(FindLine(run, "replaced"), "moved") == "1" && Field(FindLine(run, "replaced"), "copied") == "1",
              "L.10 identity: the child replaced the file at the verified phase");
    f.Require(Field(add, "code") == "FILESPACE.VERIFY_FAILED" && Field(add, "detail") == "12",
              "L.10 identity: VERIFY_FAILED detail 12 (got " + Field(add, "code") + " " + Field(add, "detail") + ")");
    const auto replacement = gr::RawPageZero(fx.directory() / "m.sbfs", S);
    const auto rootzero = gr::RawPageZero(fx.database_path(), S);
    f.Require(replacement && rootzero && replacement->bootstrap.filespace_uuid == rootzero->bootstrap.filespace_uuid,
              "L.10 identity: the replacement (not the run's file) is still at the locator: never unlinked");
    const auto o = open_run(fx.database_path().string(), f, "L.10 identity");
    f.Require(Field(FindLine(o, "open"), "members") == "1", "L.10 identity: nothing committed (the root only)");
    fs::remove(fx.directory() / "m.sbfs");        // the proof's own replacement
    fs::remove(fx.directory() / "m.sbfs.made");   // the run's file the proof moved aside
    rep.Report("L.10 identity changed", f);
  }
  // ================================================================ L.13 six members, one per page size
  {
    st::ProofFinding f;
    st::NativeProofFixture fx(S, "r4_fs_live_multi");
    f.Require(fx.Create(T0).ok, "L.13: created");
    const auto run = RunChild(add_cmd(fx.database_path().string(), "unused.sbfs", S, "multi"));
    Dump(f, run);
    f.Require(run.status == 0, "L.13: the child ran clean: status " + std::to_string(run.status));
    std::map<std::string, st::NativeProofFixture::DeclaredFile> declared;
    declared[fx.database_file_name()] = {S, T0};
    std::size_t expected_supplied = 1;
    std::vector<std::pair<u32, std::string>> members;
    for (const u32 S2 : {4096u, 8192u, 16384u, 32768u, 65536u, 131072u}) {
      const std::string sz = std::to_string(S2);
      const auto add = FindLine(run, "add_" + sz);
      f.Note(add);
      f.Require(Field(add, "code") == "FILESPACE.ADD_COMPLETED" && Field(add, "admission") == "2",
                "L.13 (" + std::to_string(S) + ", " + sz + "): completed and admitted LIVE (got " + Field(add, "code") + " admission " + Field(add, "admission") +
                    " detail " + Field(add, "admission_detail") + ")");
      ++expected_supplied;
      const auto ms = FindLine(run, "members_" + sz);
      f.Require(Field(ms, "supplied") == std::to_string(expected_supplied), "L.13 (" + std::to_string(S) + ", " + sz + "): the cohort supplies " +
                                                                                std::to_string(expected_supplied) + " members: " + ms);
      const auto fact = Fact(run, "members_" + sz, Field(add, "filespace"));
      const std::string loc = "m_" + sz + ".sbfs";
      f.Require(!fact.empty() && Field(fact, "page_size") == sz && Field(fact, "page_zero_sha256") == RawPageZeroSha(fx.directory() / loc, S2),
                "L.13 (" + std::to_string(S) + ", " + sz + "): supplied at its own size, page zero equal to the independent hash");
      f.Require(Field(FindLine(run, "names_" + sz), "error") == "0", "L.13 (" + std::to_string(S) + ", " + sz + "): names read after the admission");
      Timing(run, "timing_" + sz, S, S2);
      declared[loc] = {S2, gr::MemberTotal(S2)};  // OLD SmallTotal (2026-12-15, member)
      members.push_back({S2, Field(add, "filespace")});
    }
    {
      const auto login = FindLine(run, "login_after_all");
      const std::string e = Field(login, "error");
      const bool verdict = e == "principal_absent" || e == "principal_wrong_family" || e == "principal_not_active" || e == "credential_absent" ||
                           e == "credential_unsupported" || e == "password_mismatch" || e == "principal_generation_invalid" ||
                           e == "external_binding_refused";
      f.Note(login);
      f.Require(Field(login, "scope") == "none" && verdict, "L.13: after six mixed-size admissions the credential tier reads (a verdict, not an infrastructure cause): " + login);
      f.Require(Field(FindLine(run, "session_after_all"), "ok") == "1", "L.13: a session opened after six admissions commits");
      const auto catalog = FindLine(run, "catalog_after_all");
      f.Require(Field(catalog, "ok") == "1" && Field(catalog, "members") == "7", "L.13: the committed catalog reads seven members: " + catalog);
    }
    f.Require(Field(FindLine(run, "loop_close"), "ok") == "1", "L.13: the loop closes OK with seven members");
    for (const auto& l : Lines(run, "flock_before_close")) f.Require(Field(l, "taken") == "0", "L.13: while serving, each member is held: " + l);
    for (const auto& l : Lines(run, "flock_after_close")) f.Require(Field(l, "taken") == "1", "L.13: after the close, each member is released: " + l);
    f.Require(Lines(run, "flock_after_close").size() == 6, "L.13: six members were checked");
    const auto o = open_run(fx.database_path().string(), f, "L.13");
    f.Require(Field(FindLine(o, "open"), "mode") == "normal" && Field(FindLine(o, "open"), "members") == "7", "L.13: a NEW process opens seven members");
    for (const auto& [S2, id] : members) {
      f.Require(Field(member_line(o, id), "disposition") == "admit", "L.13: the reopen admits the " + std::to_string(S2) + " member");
      const auto mz = gr::RawPageZero(fx.directory() / ("m_" + std::to_string(S2) + ".sbfs"), S2);
      f.Require(mz && IdHex(mz->bootstrap.filespace_uuid) == id && mz->bootstrap.page_size_bytes == S2,
                "L.13: raw page zero of the " + std::to_string(S2) + " member names it at its size");
    }
    rep.Report("L.13 six members, every pair for this root", f);
    rep.Report("L.13 declared files", fx.AssertDeclaredFiles(declared));
  }
  return rep.Finish("r4_fs_live", S, fixture);
}
