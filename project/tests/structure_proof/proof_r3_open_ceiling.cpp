// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_PROOF_R3_OPEN_CEILING (filespace catalog P5a; P5a-1 SB_OPEN_STAGE_MODEL, owner 2026-12-12: Finding 1 = "check twice", phasing P5a-1).
//
// OLD (P5a round 1, withdrawn): the open's ceiling compared the cohort's GOVERNED bytes with the page-buffer pool limit, and B/C reached the member and
// live-admission paths through a test seam. NEW (P5a-1): the open's first check (C1) is the STAGE MODEL (the peak of the native-storage reservations the
// open holds at once, with the built-in credential tier, catalog scale 1 and the smallest exact capture: a lower bound) against the process's
// native-storage headroom, before anything is reserved;
// the live admission checks its own need against the headroom. No seam: every pressure below is real (the production limit, or a real reservation).
//
// On PRODUCTION-created databases at page size S, every open in a NEW process (the serving child sb_proof_r4_fs_add_child: StartHostedEngine, the real
// agent frame), configured through the PRODUCTION setting server.memory.page_buffer_pool_limit_bytes (env SB_PROOF_PAGE_BUFFER_POOL_LIMIT in the child).
// The oracle is the governed memory manager itself, enforcing the limit in that new process. U = the page-buffer bytes the process holds before the open
// (512 MiB less A.2's headroom), so a limit L leaves L - U for the open.
//   A.2  the default policy: a normal open; the facts carry C1, the headroom, and the model fed the measured tier and final scale (the real peak), whose
//        stage is the open verification; C1 <= peak (the gap is the credential tier's growth and the capture's rows: the band P5a-2's second check
//        narrows).
//   A.3  L = U + C1 - 1: refused DATABASE.OPEN_NATIVE_BUDGET_CEILING_EXCEEDED at step "limits" with requested_bytes = C1, available_bytes = C1 - 1,
//        members 1; the file unchanged (sha256); only the database file.
//   A.4  L = U + peak: the open serves (the model covers every reservation the open holds at once), and reports the same peak.
//   A.5  L = U + peak - 1: the open does NOT serve (the model is the exact peak, not a loose bound); the refusal is not the ceiling code (that band is
//        P5a-2's C2: noted); when the peak stage is the verification the file is unchanged (nothing has written yet).
//   B    a two-member cohort (root at S + a member ADDed through the engine API at S2 = 2*S, 65536 at 131072): the reopen serves both and C1 counts the
//        member. L = U + C1(root) - 1: refused at the root-only step (members 1). L = U + C1(two) - 1: refused at the member step, requested = C1(two),
//        members 2. L = U + peak(two): serves both. Root and member files unchanged; declared files only.
//   C    live admission (P4b) under REAL pressure: the child holds a page_buffer capacity reservation leaving exactly R - 1 bytes of headroom, R = the
//        admission's need as B's live admission reported it: the ADD commits (FILESPACE.ADD_COMPLETED), its admission defers
//        FILESPACE.ADMISSION_DEFERRED_BUDGET_CEILING (25) with detail ceiling_exceeded (4), requested R, available R - 1; a new process admits the member at
//        open. C.2: leaving exactly R, the admission is live (2): the need covers every grant it takes.
// Usage: --page-size S --child-bin PATH

#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"

#include <algorithm>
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
const char* kCeilingCode = "DATABASE.OPEN_NATIVE_BUDGET_CEILING_EXCEEDED";

struct ChildRun {
  int status = -1;
  std::vector<std::string> lines;
};
// `limit`: the production setting server.memory.page_buffer_pool_limit_bytes; `leave`: the page-buffer headroom the child leaves by a real capacity
// reservation once it serves (SB_PROOF_LEAVE_NATIVE_STORAGE); 0 = not set.
ChildRun RunChild(const std::string& command, u64 limit, u64 leave = 0) {
  ChildRun run;
  std::string env = limit ? "SB_PROOF_PAGE_BUFFER_POOL_LIMIT=" + std::to_string(limit) + " " : std::string();
  if (leave) env += "SB_PROOF_LEAVE_NATIVE_STORAGE=" + std::to_string(leave) + " ";
  FILE* pipe = ::popen((env + command + " 2>&1").c_str(), "r");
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
std::string FindLine(const ChildRun& run, const std::string& tag) {
  for (const auto& l : run.lines)
    if (l.rfind("PROOF " + tag + " ", 0) == 0) return l;
  return {};
}
std::vector<std::string> Lines(const ChildRun& run, const std::string& tag) {
  std::vector<std::string> out;
  for (const auto& l : run.lines)
    if (l.rfind("PROOF " + tag + " ", 0) == 0) out.push_back(l);
  return out;
}
// "REFUSED <code>" and "REFUSED_FIELD key=value"
std::string Refused(const ChildRun& run) {
  for (const auto& l : run.lines)
    if (l.rfind("REFUSED ", 0) == 0) return l.substr(8);
  return {};
}
std::string RefusedField(const ChildRun& run, const std::string& key) {
  for (const auto& l : run.lines)
    if (l.rfind("REFUSED_FIELD " + key + "=", 0) == 0) return l.substr(15 + key.size());
  return {};
}
void Dump(st::ProofFinding& f, const ChildRun& run) {
  for (const auto& l : run.lines)
    if (l.rfind("PROOF ", 0) != 0) f.Note("child: " + l);
}
u64 U64(const std::string& text) {
  if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos) return 0;
  return std::stoull(text);
}
constexpr u64 kDefaultLimit = 512ull << 20;  // the default policy's page-buffer pool limit (memory.cpp DefaultLocalEngineMemoryPolicy)
constexpr const char* kVerificationStage = "5";  // OpenStage::open_verification
// NEW (2026-12-15, stored resource pack): the open verification's resource stage (base + capture + verification + the retained artifacts and
// three times the largest body, held at once INSIDE the verification) is now the peak; nothing has written when it is reserved either.
constexpr const char* kResourceStage = "7";  // OpenStage::resource_artifacts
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
  std::printf("PROOF r3_open_ceiling page_size=%u%s\n", S, S == 4096 ? " (tentative size)" : "");
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r3_open_ceiling");
  const u64 T0 = gr::SmallTotal(S);
  const auto created = fixture.Create(T0);
  {
    st::ProofFinding head;
    head.Require(created.ok, "A.1 the database is created: " + created.code + " " + created.detail);
    head.Require(!child_bin.empty() && fs::exists(child_bin), "A.1 --child-bin names the serving child");
    rep.Report("A.1 inputs", head);
    if (!head.ok) return rep.Finish("r3_open_ceiling", S, fixture) | 1;
  }
  const std::string db = fixture.database_path().string();
  const auto open_cmd = [&](const std::string& path) { return "'" + child_bin + "' open '" + path + "'"; };
  // ---- A.2 the default policy
  u64 C1 = 0, PEAK = 0, U = 0;
  std::string peak_stage;
  {
    st::ProofFinding f;
    const auto run = RunChild(open_cmd(db), 0);
    Dump(f, run);
    const auto budget = FindLine(run, "budget");
    f.Note("budget: " + budget);
    C1 = U64(Field(budget, "c1_bytes"));
    PEAK = U64(Field(budget, "peak_bytes"));
    const u64 headroom = U64(Field(budget, "headroom_bytes"));
    peak_stage = Field(budget, "peak_stage");
    f.Require(run.status == 0 && Field(FindLine(run, "open"), "mode") == "normal", "A.2: the default policy serves the database (normal open)");
    f.Require(Field(budget, "policy_page_buffer_limit") == std::to_string(kDefaultLimit), "A.2: the default page-buffer pool limit is 512 MiB");
    f.Require(C1 > 0 && PEAK >= C1 && headroom > C1 && headroom <= kDefaultLimit,
              "A.2: C1 " + std::to_string(C1) + " <= the measured-tier peak " + std::to_string(PEAK) + ", both within the headroom " + std::to_string(headroom));
    // OLD: peak_stage == kVerificationStage. NEW (2026-12-15): the resource stage inside the verification.
    f.Require(peak_stage == kResourceStage, "A.2: the peak stage is the open verification's resource stage (got " + peak_stage + ")");
    U = kDefaultLimit - headroom;
    f.Note("A.2: U (page-buffer bytes held before the open) = " + std::to_string(U) + "; peak - C1 (P5a-2's band) = " +
           std::to_string(PEAK - C1));
    rep.Report("A.2 default policy", f);
    if (!f.ok) return rep.Finish("r3_open_ceiling", S, fixture) | 1;
  }
  // ---- A.3 one byte under C1
  {
    st::ProofFinding f;
    const auto before = fixture.DatabaseDigest();
    const auto run = RunChild(open_cmd(db), U + C1 - 1);
    Dump(f, run);
    f.Require(run.status != 0 && Refused(run) == kCeilingCode, "A.3: one byte under C1: refused " + std::string(kCeilingCode) + " (got '" + Refused(run) + "')");
    f.Require(RefusedField(run, "requested_bytes") == std::to_string(C1) && RefusedField(run, "available_bytes") == std::to_string(C1 - 1) &&
                  // OLD: stage open_verification. NEW (owner ruling D, 2026-12-16): C1 includes the resource stage (page zero's figure), so
                  // C1's own peak stage is the resource stage.
                  RefusedField(run, "members") == "1" && RefusedField(run, "check") == "c1" && RefusedField(run, "stage") == "resource_artifacts",
              "A.3: the vector carries requested_bytes " + std::to_string(C1) + ", available_bytes " + std::to_string(C1 - 1) +
                  ", members 1, check c1, stage resource_artifacts (got " + RefusedField(run, "requested_bytes") + "/" + RefusedField(run, "available_bytes") +
                  "/" + RefusedField(run, "members") + "/" + RefusedField(run, "check") + "/" + RefusedField(run, "stage") + ")");
    f.Require(fixture.DatabaseDigest() == before, "A.3: the refused open left the file unchanged (sha256)");
    rep.Report("A.3 one byte under C1", f);
    rep.Report("A.3 only the database file", fixture.AssertSingleFile());
  }
  // ---- A.4 exactly the peak
  {
    st::ProofFinding f;
    const auto run = RunChild(open_cmd(db), U + PEAK);
    Dump(f, run);
    f.Require(run.status == 0 && Field(FindLine(run, "open"), "mode") == "normal",
              "A.4: a limit leaving exactly the modelled peak serves (status " + std::to_string(run.status) + " refused '" + Refused(run) + "')");
    f.Require(Field(FindLine(run, "budget"), "peak_bytes") == std::to_string(PEAK), "A.4: the same peak is reported");
    rep.Report("A.4 exactly the peak", f);
  }
  // ---- A.5 one byte under the peak
  {
    st::ProofFinding f;
    const auto before = fixture.DatabaseDigest();
    const auto run = RunChild(open_cmd(db), U + PEAK - 1);
    Dump(f, run);
    f.Note("A.5: one byte under the peak: status " + std::to_string(run.status) + " refused '" + Refused(run) + "' (C1 admits it: the C2 band, P5a-2)");
    f.Require(run.status != 0, "A.5: a limit one byte under the modelled peak does not serve (the model is the exact peak)");
    f.Require(Refused(run) != kCeilingCode, "A.5: C1 admits it (C1 <= peak): not the ceiling code until C2 (P5a-2)");
    // NEW (owner ruling D, 2026-12-16, one code per cause): at the resource stage peak, the refused reservation is the resource stage's, with its own code.
    // 2026-12-17 (point 3 option 1): every out-of-memory failure in the resource stage (reservation, adopt, arena, block, page decode,
    // cohort table, Load17) now carries this code (OLD: only the reservation did; the others were DATABASE.OPEN_VERIFICATION_FAILED memory_failure).
    if (peak_stage == kResourceStage)
      f.Require(Refused(run) == "DATABASE.OPEN_NATIVE_RESOURCE_MEMORY_REFUSED",
                "A.5: the peak is the resource stage, so the refusal is DATABASE.OPEN_NATIVE_RESOURCE_MEMORY_REFUSED (got '" + Refused(run) + "')");
    if (peak_stage == kVerificationStage || peak_stage == kResourceStage)  // OLD: kVerificationStage only (2026-12-15: the resource stage is in the verification)
      f.Require(fixture.DatabaseDigest() == before, "A.5: refused at the verification, before any write: the file is unchanged (sha256)");
    rep.Report("A.5 one byte under the peak", f);
    rep.Report("A.5 only the database file", fixture.AssertSingleFile());
  }
  // ---- B a two-member cohort
  const u32 S2 = S == 131072 ? 65536 : S * 2;
  const u64 M = gr::MemberTotal(S2);  // OLD SmallTotal (2026-12-15: a member carries no pack; same figure)
  const auto add_cmd = [&](const std::string& path) {
    return "'" + child_bin + "' add '" + path + "' m.sbfs 5 " + std::to_string(M) + " " + std::to_string(S2) + " fcma single";
  };
  u64 R = 0;
  {
    st::ProofFinding f;
    st::NativeProofFixture fx(S, "r3_open_ceiling_sum");
    f.Require(fx.Create(T0).ok, "B: created");
    const auto add = RunChild(add_cmd(fx.database_path().string()), 0);
    Dump(f, add);
    const auto add_line = FindLine(add, "add");
    f.Note("B add: " + add_line);
    f.Require(Field(add_line, "code") == "FILESPACE.ADD_COMPLETED" && Field(add_line, "admission") == "2",
              "B: a member at " + std::to_string(S2) + " is ADDed and admitted live (got " + Field(add_line, "code") + "/" + Field(add_line, "admission") + ")");
    R = U64(Field(add_line, "admission_requested_bytes"));
    f.Require(R > 0 && U64(Field(add_line, "admission_available_bytes")) >= R, "B: the live admission reports its need R = " + std::to_string(R) +
                                                                               " within its headroom");
    const auto at = RunChild(open_cmd(fx.database_path().string()), 0);
    Dump(f, at);
    const auto budget = FindLine(at, "budget");
    f.Note("B reopen budget: " + budget);
    const u64 c1_two = U64(Field(budget, "c1_bytes")), peak_two = U64(Field(budget, "peak_bytes"));
    f.Require(Field(FindLine(at, "open"), "members") == "2" && c1_two > C1 && peak_two >= c1_two,
              "B: the reopen serves two members; C1 counts the member (" + std::to_string(c1_two) + " > the root's " + std::to_string(C1) + ")");
    const auto before = fx.DatabaseDigest();
    const auto member_before = st::NativeProofFixture::DigestOf(fx.directory() / "m.sbfs");
    const auto root_under = RunChild(open_cmd(fx.database_path().string()), U + C1 - 1);
    Dump(f, root_under);
    f.Require(Refused(root_under) == kCeilingCode && RefusedField(root_under, "requested_bytes") == std::to_string(C1) &&
                  RefusedField(root_under, "members") == "1",
              "B: one byte under the root's C1: refused at the root-only step, members 1 (got '" + Refused(root_under) + "' " +
                  RefusedField(root_under, "requested_bytes") + "/" + RefusedField(root_under, "members") + ")");
    const auto under = RunChild(open_cmd(fx.database_path().string()), U + c1_two - 1);
    Dump(f, under);
    f.Require(Refused(under) == kCeilingCode && RefusedField(under, "requested_bytes") == std::to_string(c1_two) && RefusedField(under, "members") == "2" &&
                  RefusedField(under, "available_bytes") == std::to_string(c1_two - 1),
              "B: one byte under the two-member C1: refused at the member step with requested_bytes = C1(two) and members 2 (got '" + Refused(under) + "' " +
                  RefusedField(under, "requested_bytes") + "/" + RefusedField(under, "members") + "/" + RefusedField(under, "available_bytes") + ")");
    const auto exact = RunChild(open_cmd(fx.database_path().string()), U + peak_two);
    Dump(f, exact);
    f.Require(exact.status == 0 && Field(FindLine(exact, "open"), "members") == "2",
              "B: a limit leaving exactly the two-member peak serves both (status " + std::to_string(exact.status) + " refused '" + Refused(exact) + "')");
    f.Require(fx.DatabaseDigest() == before && st::NativeProofFixture::DigestOf(fx.directory() / "m.sbfs") == member_before,
              "B: the refused opens left the root and the member unchanged (sha256)");
    std::map<std::string, st::NativeProofFixture::DeclaredFile> declared;
    declared[fx.database_file_name()] = {S, T0};
    declared["m.sbfs"] = {S2, M};
    rep.Report("B sum over members", f);
    rep.Report("B declared files", fx.AssertDeclaredFiles(declared));
  }
  // ---- C live admission under real pressure
  for (const bool exact : {false, true}) {
    st::ProofFinding f;
    const std::string tag = exact ? "C.2" : "C";
    st::NativeProofFixture fx(S, exact ? "r3_open_ceiling_live_exact" : "r3_open_ceiling_live");
    f.Require(fx.Create(T0).ok && R > 1, tag + ": created (R " + std::to_string(R) + ")");
    const u64 leave = exact ? R : R - 1;
    const auto add = RunChild(add_cmd(fx.database_path().string()), 0, leave);
    Dump(f, add);
    const auto line = FindLine(add, "add");
    f.Note(tag + " ballast: " + FindLine(add, "ballast") + " add: " + line);
    f.Require(Field(line, "code") == "FILESPACE.ADD_COMPLETED" && Field(line, "state") == "1",
              tag + ": with " + std::to_string(leave) + " bytes of headroom the ADD commits (got " + Field(line, "code") + ")");
    f.Require(Field(line, "admission_requested_bytes") == std::to_string(R) && Field(line, "admission_available_bytes") == std::to_string(leave),
              tag + ": the admission checked its need R against the headroom left (got " + Field(line, "admission_requested_bytes") + "/" +
                  Field(line, "admission_available_bytes") + ")");
    if (exact) {
      f.Require(Field(line, "admission") == "2" && Field(line, "admission_detail") == "0",
                "C.2: exactly R of headroom: the admission is live (2): the need covers every grant (got " + Field(line, "admission") + "/" +
                    Field(line, "admission_detail") + ")");
    } else {
      f.Require(Field(line, "admission") == "25" && Field(line, "admission_detail") == "4",
                "C: R - 1 of headroom: deferred ADMISSION_DEFERRED_BUDGET_CEILING (25) with detail ceiling_exceeded (4) (got " + Field(line, "admission") + "/" +
                    Field(line, "admission_detail") + ")");
      const auto o = RunChild(open_cmd(fx.database_path().string()), 0);
      Dump(f, o);
      bool admitted = false;
      for (const auto& l : Lines(o, "member"))
        if (Field(l, "root") == "0") admitted = Field(l, "disposition") == "admit" && Field(l, "page_size") == std::to_string(S2);
      f.Require(Field(FindLine(o, "open"), "members") == "2" && admitted, "C: a new process at the default policy admits the member at open");
    }
    std::map<std::string, st::NativeProofFixture::DeclaredFile> declared;
    declared[fx.database_file_name()] = {S, T0};
    declared["m.sbfs"] = {S2, M};
    rep.Report(tag + " live admission under real pressure", f);
    rep.Report(tag + " declared files", fx.AssertDeclaredFiles(declared));
  }
  return rep.Finish("r3_open_ceiling", S, fixture);
}
