// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_PROOF_R4_FS_ADD (filespace catalog P4a: offline ADD FILESPACE through the engine API; owner 2026-12-10 careful write in ONE snapshot transaction).
//
// On a PRODUCTION-created database at page size S, with the serving child sb_proof_r4_fs_add_child (one production open per process, the real agent frame):
//   A.2  ADD through the engine API (authorization = FCMA's principal): FILESPACE.ADD_COMPLETED, state online (1), admission live (P4b, SB_FILESPACE_LIVE_ADMISSION;
//        OLD P4a: at_next_open), a new filespace UUID,
//        the transaction UUID of the worker's ONE transaction; FCMA launched the worker (add_started 1).
//   A.3  the same request again: replayed (same filespace UUID); the same request UUID with another locator: REQUEST_RETRY_CONFLICT; a new request at the bound
//        locator: LOCATOR_IN_USE (cause locator_bound); a new request with the same name: NAME_CONFLICT, and nothing is created at its locator.
//   A.4  a NEW process opens the database: the open is normal and admits the new member (catalog + directory, supplied, role/state/page size as requested).
//   A.5  the directory holds EXACTLY the root and the member, each a whole number of its own pages (AssertDeclaredFiles).
//   A.6  a principal that is not an agent of this database (the user path): PERMISSION_DENIED and no file (the user + role projection is not built: this check
//        proves the REFUSAL, which is what P4a builds; the user ADD itself is RED in proof_r4_fs_unbuilt).
//   B    admission refusals (no effect, no file): a subdirectory locator (LOCATOR_POLICY_REFUSED), kind 2 without the right (LOCATOR_POLICY_REFUSED), an unknown
//        profile (PAGE_PROFILE_UNSUPPORTED), 2 pages (INITIAL_SIZE_INVALID), role 1 (ROLE_INVALID_FOR_ADD), no name (NAME_REQUIRED), a foreign file at the
//        locator (LOCATOR_IN_USE locator_foreign_file, the file untouched).
//   C    a policy forced end of T at the verified phase (commit with a replacement transaction, and rollback): TRANSACTION_ENDED_BY_POLICY, the ADD's own file
//        unlinked, no slot / manifest / locator row (the replacement transaction holds nothing of the ADD); the reopen is normal with the root only.
//   D    shutdown while the worker is at the file-built phase: CANCELLED, the file unlinked, nothing committed, no ADD worker left.
//   E    a crash at each publish point (1 slot, 2 rows, 3 evidence: before the commit; 4 after the commit): 1-3 reopen normally (never refused) with no
//        catalog row for the member, the member is NOT admitted, its file stays at the locator (orphan reclaim is not built: a new ADD at that locator is
//        LOCATOR_IN_USE); 4 reopens with the member admitted.
//   F    a member of ANOTHER page size than the root (an explicit profile): admitted at its own size.
// Usage: --page-size S --child-bin PATH

#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"

#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include <sys/wait.h>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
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
  std::printf("PROOF r4_fs_add page_size=%u%s\n", S, S == 4096 ? " (tentative size)" : "");
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r4_fs_add");
  const u64 T0 = 2 * gr::MemberTotal(S) + gr::NativeResourceContentPages(S);  // OLD 2 * SmallTotal(S) (2026-12-15: twice the old room plus ONE pack extent)
  const auto created = fixture.Create(T0);
  if (!created.ok) {
    std::printf("A.1 FAIL create refused: %s %s\n", created.code.c_str(), created.detail.c_str());
    return rep.Finish("r4_fs_add", S, fixture) | 1;
  }
  {
    st::ProofFinding head;
    head.Require(!child_bin.empty() && fs::exists(child_bin), "A.1 --child-bin names the serving child");
    rep.Report("A.1 inputs", head);
    if (!head.ok) return rep.Finish("r4_fs_add", S, fixture) | 1;
  }
  // the ADD runs on a database of its own (its directory then holds two files; the Finish() single-file assertion keeps the first fixture)
  st::NativeProofFixture target(S, "r4_fs_add_target");
  const auto made = target.Create(T0);
  const std::string db = target.database_path().string();
  const std::string member = "member_one.sbfs";
  const u64 member_pages = gr::MemberTotal(S);  // OLD SmallTotal (2026-12-15: a member carries no pack; same figure)
  const unsigned role = 5;
  std::string filespace;
  {
    st::ProofFinding f;
    f.Require(made.ok, "A.2: the target database is created: " + made.code);
    const auto run = RunChild("'" + child_bin + "' add '" + db + "' " + member + " " + std::to_string(role) + " " + std::to_string(member_pages) + " " +
                              std::to_string(S) + " fcma");
    Dump(f, run);
    const auto add = FindLine(run, "add");
    f.Note("add: " + add);
    f.Note("agents: " + FindLine(run, "agents"));
    f.Note("frame: " + FindLine(run, "frame"));
    f.Require(run.status == 0, "A.2: the serving child ran clean: status " + std::to_string(run.status));
    f.Require(Field(add, "code") == "FILESPACE.ADD_COMPLETED", "A.2: the ADD completed: " + Field(add, "code") + " detail " + Field(add, "detail"));
    // OLD (P4a): admission == "1" (at the next open). NEW (P4b, owner 2026-12-11): the member is admitted LIVE in the same process (2); proof_r4_fs_live proves it.
    f.Require(Field(add, "state") == "1" && Field(add, "admission") == "2" && Field(add, "replayed") == "0",
              "A.2: committed online, admitted live, not a replay");
    filespace = Field(add, "filespace");
    f.Require(filespace.size() == 32 && filespace != kNil && Field(add, "transaction") != kNil, "A.2: a new filespace UUID and the worker's transaction UUID");
    f.Require(Field(add, "total_pages") == std::to_string(member_pages), "A.2: the member's page zero declares the requested pages");
    f.Require(Field(FindLine(run, "frame"), "add_started") == "1", "A.2: FCMA launched ONE ADD worker");
    const auto agents = FindLine(run, "agents");
    f.Require(Field(agents, "worker") != kNil && Field(agents, "worker") != Field(agents, "fcma"), "A.2: the worker holds its own principal");
    rep.Report("A.2 add", f);
    st::ProofFinding g;
    const auto replay = FindLine(run, "replay");
    g.Require(Field(replay, "code") == "FILESPACE.ADD_COMPLETED" && Field(replay, "replayed") == "1" && Field(replay, "filespace") == filespace,
              "A.3: the same request replays the committed outcome: " + replay);
    g.Require(Field(FindLine(run, "retry_conflict"), "code") == "FILESPACE.REQUEST_RETRY_CONFLICT", "A.3: same request UUID, other locator: REQUEST_RETRY_CONFLICT");
    const auto bound = FindLine(run, "bound");
    g.Require(Field(bound, "code") == "FILESPACE.LOCATOR_IN_USE" && Field(bound, "cause") == "1", "A.3: a new request at the bound locator: LOCATOR_IN_USE locator_bound");
    g.Require(Field(FindLine(run, "name_conflict"), "code") == "FILESPACE.NAME_CONFLICT", "A.3: the same name: NAME_CONFLICT");
    g.Require(!fs::exists(target.directory() / (member + "_named")) && !fs::exists(target.directory() / (member + "_other")),
              "A.3: no refused request left a file");
    rep.Report("A.3 replay and refusals", g);
  }
  {
    st::ProofFinding f;
    const auto run = RunChild("'" + child_bin + "' open '" + db + "'");
    Dump(f, run);
    f.Require(run.status == 0, "A.4: a NEW process opens the database: status " + std::to_string(run.status));
    const auto open = FindLine(run, "open");
    f.Note("open: " + open);
    f.Require(Field(open, "mode") == "normal" && Field(open, "members") == "2", "A.4: the open is normal with two members");
    std::string m;
    for (const auto& l : Lines(run, "member")) {
      f.Note("member: " + l);
      if (Field(l, "filespace") == filespace) m = l;
    }
    f.Require(!m.empty() && Field(m, "disposition") == "admit" && Field(m, "supplied") == "1" && Field(m, "catalog") == "1" && Field(m, "directory") == "1",
              "A.4: the added member is admitted, supplied, in the catalog and the directory");
    f.Require(Field(m, "role") == std::to_string(role) && Field(m, "catalog_state") == "1" && Field(m, "directory_state") == "1" &&
                  Field(m, "page_size") == std::to_string(S),
              "A.4: role, online state and its own page size as requested");
    rep.Report("A.4 reopen", f);
  }
  {
    std::map<std::string, st::NativeProofFixture::DeclaredFile> declared;
    declared[target.database_file_name()] = {S, T0};
    declared[member] = {S, member_pages};
    rep.Report("A.5 the directory holds exactly the declared files", target.AssertDeclaredFiles(declared));
  }
  {
    st::ProofFinding f;
    const auto run = RunChild("'" + child_bin + "' add '" + db + "' member_user.sbfs " + std::to_string(role) + " " + std::to_string(member_pages) + " " +
                              std::to_string(S) + " user");
    Dump(f, run);
    const auto add = FindLine(run, "add");
    f.Note("add: " + add);
    f.Require(Field(add, "code") == "FILESPACE.PERMISSION_DENIED" && Field(add, "detail") == "1", "A.6: a non-agent principal is refused PERMISSION_DENIED");
    f.Require(!fs::exists(target.directory() / "member_user.sbfs"), "A.6: the refusal created no file");
    rep.Report("A.6 authorization refusal", f);
  }
  {
    // A.7 (owner Q3): a REAL pack agent principal of this database that lacks FILESPACE_LIFECYCLE_CONTROL in its projected rights (PAMA) is refused
    // PERMISSION_DENIED detail 2, with no effect. (A user + role caller: RED until P7, proof_r2_growth_agents_unbuilt / the P4a report.)
    st::ProofFinding f;
    const auto run = RunChild("'" + child_bin + "' add '" + db + "' member_pama.sbfs " + std::to_string(role) + " " + std::to_string(member_pages) + " " +
                              std::to_string(S) + " pama single");
    Dump(f, run);
    const auto add = FindLine(run, "add");
    f.Note("add: " + add);
    f.Require(Field(FindLine(run, "agents"), "pama_lifecycle") == "0", "A.7: precondition: PAMA's projected rights lack FILESPACE_LIFECYCLE_CONTROL");
    f.Require(Field(add, "code") == "FILESPACE.PERMISSION_DENIED" && Field(add, "detail") == "2", "A.7: a pack agent lacking the right is refused PERMISSION_DENIED (detail 2)");
    f.Require(!fs::exists(target.directory() / "member_pama.sbfs"), "A.7: the refusal created no file");
    rep.Report("A.7 a pack principal lacking the right", f);
  }
  const auto open_lines = [&](const std::string& path, st::ProofFinding& f, const std::string& tag) {
    const auto run = RunChild("'" + child_bin + "' open '" + path + "'");
    Dump(f, run);
    f.Require(run.status == 0, tag + ": a NEW process opens the database (never refused): status " + std::to_string(run.status));
    f.Note(tag + " open: " + FindLine(run, "open"));
    for (const auto& l : Lines(run, "member")) f.Note(tag + " member: " + l);
    return run;
  };
  const auto add_cmd = [&](const std::string& path, const std::string& loc, u32 size, const std::string& mode) {
    return "'" + child_bin + "' add '" + path + "' " + loc + " " + std::to_string(role) + " " + std::to_string(member_pages) + " " + std::to_string(size) + " fcma " + mode;
  };
  // ================================================================ B refusals
  {
    st::ProofFinding f;
    st::NativeProofFixture fx(S, "r4_fs_add_refusals");
    f.Require(fx.Create(T0).ok, "B: created");
    const auto run = RunChild(add_cmd(fx.database_path().string(), "m.sbfs", S, "refusals"));
    Dump(f, run);
    f.Require(run.status == 0, "B: the child ran clean");
    const std::map<std::string, std::string> expect{{"ref_subdir", "FILESPACE.LOCATOR_POLICY_REFUSED"}, {"ref_kind2", "FILESPACE.LOCATOR_POLICY_REFUSED"},
                                                     {"ref_profile", "FILESPACE.PAGE_PROFILE_UNSUPPORTED"}, {"ref_size", "FILESPACE.INITIAL_SIZE_INVALID"},
                                                     {"ref_role", "FILESPACE.ROLE_INVALID_FOR_ADD"}, {"ref_noname", "FILESPACE.NAME_REQUIRED"},
                                                     {"ref_foreign", "FILESPACE.LOCATOR_IN_USE"}};
    for (const auto& [tag, code] : expect) {
      const auto line = FindLine(run, tag);
      f.Note(line);
      f.Require(Field(line, "code") == code, "B: " + tag + " is " + code + " (got " + Field(line, "code") + ")");
    }
    f.Require(Field(FindLine(run, "ref_foreign"), "cause") == "2", "B: the foreign file is cause locator_foreign_file");
    f.Require(!fs::exists(fx.directory() / "m.sbfs") && !fs::exists(fx.directory() / "sub"), "B: no refusal created a file or a directory");
    f.Require(st::NativeProofFixture::DigestOf(fx.directory() / "m.sbfs_foreign") != "" && fs::file_size(fx.directory() / "m.sbfs_foreign") == 15,
              "B: the foreign file is untouched");
    fs::remove(fx.directory() / "m.sbfs_foreign");  // the proof's own file
    const auto o = open_lines(fx.database_path().string(), f, "B");
    f.Require(Field(FindLine(o, "open"), "members") == "1", "B: the refusals committed nothing (one member: the root)");
    rep.Report("B admission refusals", f);
  }
  // ================================================================ C forced end
  for (const std::string mode : {"forced_commit", "forced_rollback"}) {
    st::ProofFinding f;
    st::NativeProofFixture fx(S, "r4_fs_add_" + mode);
    f.Require(fx.Create(T0).ok, "C: created");
    const auto run = RunChild(add_cmd(fx.database_path().string(), "m.sbfs", S, mode));
    Dump(f, run);
    const auto add = FindLine(run, "add");
    f.Note(add);
    f.Note(FindLine(run, "forced"));
    f.Note(FindLine(run, "after"));
    f.Require(run.status == 0, "C " + mode + ": the child ran clean");
    f.Require(Field(FindLine(run, "hook"), "ran") == "1" && Field(FindLine(run, "forced"), "ok") == "1", "C " + mode + ": T was ended at the verified phase");
    f.Require(Field(add, "code") == "FILESPACE.ADD_TRANSACTION_ENDED_BY_POLICY", "C " + mode + ": ADD_TRANSACTION_ENDED_BY_POLICY (got " + Field(add, "code") + ")");
    f.Require(!fs::exists(fx.directory() / "m.sbfs"), "C " + mode + ": the ADD's own file is unlinked");
    const auto after = FindLine(run, "after");
    f.Require(Field(after, "members") == "1" && Field(after, "locators") == "0" && Field(after, "slots") == "1",
              "C " + mode + ": no manifest, no locator row, no slot (the replacement transaction holds nothing of the ADD)");
    const auto o = open_lines(fx.database_path().string(), f, "C " + mode);
    f.Require(Field(FindLine(o, "open"), "mode") == "normal" && Field(FindLine(o, "open"), "members") == "1", "C " + mode + ": the reopen is normal with the root only");
    rep.Report("C forced end " + mode, f);
  }
  // ================================================================ D shutdown during the ADD
  {
    st::ProofFinding f;
    st::NativeProofFixture fx(S, "r4_fs_add_cancel");
    f.Require(fx.Create(T0).ok, "D: created");
    const auto run = RunChild(add_cmd(fx.database_path().string(), "m.sbfs", S, "cancel"));
    Dump(f, run);
    const auto add = FindLine(run, "add");
    f.Note(add);
    f.Require(run.status == 0, "D: the child ran clean (the frame drained the worker)");
    f.Require(Field(FindLine(run, "hook"), "ran") == "1", "D: the shutdown came at the file-built phase");
    f.Require(Field(add, "code") == "FILESPACE.CANCELLED", "D: CANCELLED (got " + Field(add, "code") + ")");
    f.Require(!fs::exists(fx.directory() / "m.sbfs"), "D: the ADD's own file is unlinked");
    const auto o = open_lines(fx.database_path().string(), f, "D");
    f.Require(Field(FindLine(o, "open"), "members") == "1", "D: nothing committed");
    rep.Report("D shutdown during the ADD", f);
  }
  // ================================================================ E crash points
  for (int point = 1; point <= 4; ++point) {
    st::ProofFinding f;
    const std::string tag = "E crash " + std::to_string(point);
    st::NativeProofFixture fx(S, "r4_fs_add_crash" + std::to_string(point));
    f.Require(fx.Create(T0).ok, tag + ": created");
    const auto run = RunChild(add_cmd(fx.database_path().string(), "m.sbfs", S, "crash" + std::to_string(point)));
    f.Require(run.status == 86, tag + ": the child stopped at the crash point (status " + std::to_string(run.status) + ")");
    const auto o = open_lines(fx.database_path().string(), f, tag);
    const auto open = FindLine(o, "open");
    if (point == 4) {
      f.Require(Field(open, "mode") == "normal" && Field(open, "members") == "2", tag + ": committed: the reopen admits the member (two members)");
      bool admitted = false;
      for (const auto& l : Lines(o, "member"))
        if (Field(l, "root") == "0") admitted = Field(l, "disposition") == "admit" && Field(l, "catalog") == "1" && Field(l, "supplied") == "1";
      f.Require(admitted, tag + ": the member is admitted");
    } else {
      bool any_member_catalog = false, any_admitted = false;
      for (const auto& l : Lines(o, "member"))
        if (Field(l, "root") == "0") {
          any_member_catalog = any_member_catalog || Field(l, "catalog") == "1";
          any_admitted = any_admitted || Field(l, "disposition") == "admit";
        }
      f.Require(!any_member_catalog && !any_admitted, tag + ": no committed catalog row and the member is not admitted");
      f.Require(fs::exists(fx.directory() / "m.sbfs"), tag + ": the member file stays at the locator (an orphan; reclaim is not built)");
      const auto retry = RunChild(add_cmd(fx.database_path().string(), "m.sbfs", S, "single"));
      Dump(f, retry);
      f.Require(Field(FindLine(retry, "add"), "code") == "FILESPACE.LOCATOR_IN_USE",
                tag + ": a new ADD at the orphan's locator is LOCATOR_IN_USE (got " + Field(FindLine(retry, "add"), "code") + ")");
    }
    rep.Report(tag, f);
  }
  // ================================================================ F another page size
  {
    st::ProofFinding f;
    const u32 S2 = S == 131072 ? 65536 : S * 2;
    st::NativeProofFixture fx(S, "r4_fs_add_mixed");
    f.Require(fx.Create(T0).ok, "F: created");
    const auto run = RunChild(add_cmd(fx.database_path().string(), "m.sbfs", S2, "single"));
    Dump(f, run);
    f.Require(Field(FindLine(run, "add"), "code") == "FILESPACE.ADD_COMPLETED", "F: an ADD at " + std::to_string(S2) + " completes (got " + Field(FindLine(run, "add"), "code") + ")");
    const auto o = open_lines(fx.database_path().string(), f, "F");
    bool ok = false;
    for (const auto& l : Lines(o, "member"))
      if (Field(l, "root") == "0") ok = Field(l, "disposition") == "admit" && Field(l, "page_size") == std::to_string(S2);
    f.Require(ok, "F: the member is admitted at its own page size " + std::to_string(S2));
    std::map<std::string, st::NativeProofFixture::DeclaredFile> declared;
    declared[fx.database_file_name()] = {S, T0};
    declared["m.sbfs"] = {S2, member_pages};
    rep.Report("F another page size", f);
    rep.Report("F declared files", fx.AssertDeclaredFiles(declared));
  }
  return rep.Finish("r4_fs_add", S, fixture);
}
