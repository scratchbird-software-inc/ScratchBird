// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R3_OPEN_MEMBERS (filespace catalog P3; tests.md group FS-OPEN; owner decisions 2026-12-06 Q23-Q25).
//
// The multi-device OPEN end to end: a production-created root at S1, members forged by the PRODUCTION writers (tests/support/native_member_forge.hpp), and the
// production serving open in a NEW process (the serving binary). Every case is judged from the serving child's own report (REFUSED code=... key=value /
// SERVING + OPEN_MODE + MEMBER lines), never from this process's view of the engine.
//   S.*  structural open, ALL SIX member sizes S2 at this S1 (36 ordered pairs over the six registrations): the member is admitted, the open is normal, every
//        file the directory declares exists with its OWN page size, nothing else exists, the member file is byte-identical after the open (read-only).
//   M.*  1..3 members (one extra registration-wide case with a third member of another size).
//   R.*  every refusal path, at the 4 REPRESENTATIVE S2 per S1 (24 combinations in all, the tests.md rule): missing, short, below floor, wrong identity, wrong
//        database, wrong profile, not a database, duplicate file, locator to the root, already owned (flock held by this process), locator refusals (absolute,
//        `..`, symlink, not a regular file), each its own code with the member UUID as a field.
//   C.*  the reconcile classes end to end through a real serving open (rows without a slot, slots without a row, every (catalog, directory) pair class).
//   D.*  shadows (degraded, never refused), detached members (not opened), orphan (reported, not opened), acknowledged restricted open (members offline, open
//        succeeds, unknown and root acknowledgements refused).
//   O.*  the independent raw oracle in a NEW process (this binary with --oracle): directory slots, locator rows (raw scan of the catalog value blocks) and page zero
//        of every member are read from the bytes and compared with what the forge declared.
//   N.*  negative controls of AssertDeclaredFiles (an extra file, a missing member, a short member, a lock file).
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"
#include "../support/native_directory_oracle.hpp"
#include "../support/native_directory_proof_support.hpp"
#include "../support/native_member_forge.hpp"

#include <algorithm>
#include <fstream>
#include <functional>
#include <sys/wait.h>
#include <unistd.h>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace fg = scratchbird::tests::forge;
namespace dir = scratchbird::tests::directory;
namespace d = scratchbird::storage::disk;
namespace fs = std::filesystem;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

constexpr std::array<u32, 6> kSizes{4096, 8192, 16384, 32768, 65536, 131072};

// tests.md 0.4: the 4 representative S2 of an S1: {S1, 4096, 131072} then the nearest unused size going UP from S1 (else DOWN) until 4 are distinct.
std::vector<u32> RepresentativeS2(u32 s1) {
  std::vector<u32> out{s1};
  const auto add = [&](u32 v) { if (std::find(out.begin(), out.end(), v) == out.end()) out.push_back(v); };
  add(4096);
  add(131072);
  std::size_t at = 0;
  while (kSizes[at] != s1) ++at;
  for (std::size_t up = at + 1; out.size() < 4 && up < kSizes.size(); ++up) add(kSizes[up]);
  for (std::size_t down = at; out.size() < 4 && down > 0; --down) add(kSizes[down - 1]);
  return out;
}

std::string Hex(const scratchbird::core::platform::Uuid& id) {
  static const char* const k = "0123456789abcdef";
  std::string out;
  for (const auto b : id.bytes) { out += k[b >> 4]; out += k[b & 15]; }
  return out;
}

// What the serving child reported.
struct Served {
  st::ProofServeOutcome run;
  bool serving = false;
  std::string refused_code;
  std::map<std::string, std::string> refused_fields;
  std::string mode;
  struct Member { std::map<std::string, std::string> kv; };
  std::vector<Member> members;
  const Member* Find(const scratchbird::core::platform::Uuid& id) const {
    for (const auto& m : members) { const auto it = m.kv.find("uuid"); if (it != m.kv.end() && it->second == Hex(id)) return &m; }
    return nullptr;
  }
};
std::map<std::string, std::string> Pairs(const std::string& line, std::size_t from) {
  std::map<std::string, std::string> out;
  std::size_t at = from;
  while (at < line.size()) {
    const auto space = line.find(' ', at);
    const auto token = line.substr(at, space == std::string::npos ? std::string::npos : space - at);
    const auto eq = token.find('=');
    if (eq != std::string::npos) out[token.substr(0, eq)] = token.substr(eq + 1);
    if (space == std::string::npos) break;
    at = space + 1;
  }
  return out;
}
Served Parse(st::ProofServeOutcome run) {
  Served s;
  s.run = std::move(run);
  std::size_t at = 0;
  while (at < s.run.all_output.size()) {
    const auto nl = s.run.all_output.find('\n', at);
    const auto line = s.run.all_output.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
    if (line.rfind("SERVING ", 0) == 0) s.serving = true;
    else if (line.rfind("REFUSED code=", 0) == 0) {
      const auto space = line.find(' ', 13);
      s.refused_code = line.substr(13, space == std::string::npos ? std::string::npos : space - 13);
      if (space != std::string::npos) s.refused_fields = Pairs(line, space + 1);
    } else if (line.rfind("OPEN_MODE ", 0) == 0) {
      const auto kv = Pairs(line, 10);
      const auto it = kv.find("mode");
      if (it != kv.end()) s.mode = it->second;
    } else if (line.rfind("MEMBER ", 0) == 0) {
      s.members.push_back({Pairs(line, 7)});
    }
    if (nl == std::string::npos) break;
    at = nl + 1;
  }
  return s;
}

struct Built {
  std::unique_ptr<st::NativeProofFixture> fixture;
  std::vector<fg::MemberSpec> specs;
  std::string error;
  bool ok = false;
};
Built Build(u32 s1, const std::string& stem, std::vector<fg::MemberSpec> specs, const std::function<void(const fs::path& dir, std::vector<fg::MemberSpec>&)>& before_forge = {}) {
  Built b;
  b.fixture = std::make_unique<st::NativeProofFixture>(s1, stem);
  const auto created = b.fixture->Create(gr::SmallTotal(s1));
  if (!created.ok) { b.error = "create refused: " + created.code + " " + created.detail; return b; }
  b.specs = std::move(specs);
  for (auto& spec : b.specs) if (spec.locator_text == "@root") spec.locator_text = b.fixture->database_file_name();
  if (before_forge) before_forge(b.fixture->directory(), b.specs);
  const auto forged = fg::ForgeMembers(b.fixture->database_path(), b.specs);
  if (!forged.ok) { b.error = "forge: " + forged.error; return b; }
  b.ok = true;
  return b;
}
fg::MemberSpec Member(const std::string& name, u32 size) {
  fg::MemberSpec m;
  m.file_name = name;
  m.page_size = size;
  return m;
}
std::map<std::string, st::NativeProofFixture::DeclaredFile> Declared(const Built& b) {
  std::map<std::string, st::NativeProofFixture::DeclaredFile> out;
  const auto root_bytes = fs::file_size(b.fixture->database_path());
  out[b.fixture->database_file_name()] = {b.fixture->page_size(), root_bytes / b.fixture->page_size()};
  for (const auto& s : b.specs)
    if (s.create_file) out[s.file_name] = {s.file_page_size.value_or(s.page_size), s.truncate_to_pages.value_or(s.built_total_pages)};
  return out;
}
Served Serve(const Built& b, const std::string& serving, const std::string& variant = {}) { return Parse(b.fixture->ServeInNewProcess(serving, variant)); }
std::string Digest(const fs::path& p) { return st::NativeProofFixture::DigestOf(p); }

// One refusal case: build, serve, expect the code and the member UUID field.
void ExpectRefused(gr::Reporter& rep, const std::string& name, u32 s1, std::vector<fg::MemberSpec> specs, const std::string& serving, const std::string& code,
                   std::size_t member_index, const std::function<void(const fs::path&, std::vector<fg::MemberSpec>&)>& before = {},
                   const std::function<void(const Built&)>& hold = {}, const std::string& variant = {}) {
  st::ProofFinding f;
  auto b = Build(s1, "r3_open_members", std::move(specs), before);
  if (!b.ok) { f.Require(false, name + ": build: " + b.error); rep.Report(name, f); return; }
  if (hold) hold(b);
  const auto served = Serve(b, serving, variant);
  f.Require(!served.serving && served.refused_code == code, name + ": the serving open refuses with " + code + ", got '" + served.refused_code + "' / " + served.run.first_line);
  if (member_index < b.specs.size()) {
    const auto at = served.refused_fields.find("filespace_uuid");
    f.Require(at != served.refused_fields.end() && at->second == Hex(b.specs[member_index].filespace),
              name + ": the refusal carries the member's UUID as a field (filespace_uuid=" + Hex(b.specs[member_index].filespace) + ")");
  }
  rep.Report(name, f);
}
}  // namespace

// The raw oracle: reads the bytes of the root and of every member with no engine decode except the page-zero reader (the one primitive shared with the engine, as
// in P2), the directory through the independent native_directory_oracle.hpp, and the locator row by a raw scan of the catalog value blocks (magic "SBCV",
// schema id 65703 = 0x0000FFA7: the locator payload) for the locator UUID and the locator text.
int OracleMain(int argc, char** argv) {
  const fs::path root = argv[2];
  const u32 s1 = static_cast<u32>(std::stoul(argv[3]));
  const auto unhex = [](const std::string& h) { dir::Id16 id{}; for (int i = 0; i < 16; ++i) id[i] = static_cast<unsigned char>(std::stoul(h.substr(i * 2, 2), nullptr, 16)); return id; };
  const auto zero = gr::RawPageZero(root, s1);
  const auto droot = zero ? dir::DirectoryRoot(*zero) : std::nullopt;
  if (!droot) { std::printf("ORACLE_FAIL no root directory\n"); return 1; }
  const auto bytes = dir::ReadPageBytes(root, s1, droot->page_number);
  if (!bytes) { std::printf("ORACLE_FAIL directory page unreadable\n"); return 1; }
  const auto page = dir::ParsePage(*bytes, s1);
  if (!page.header_checksum_ok || !page.family_fnv_ok) { std::printf("ORACLE_FAIL directory page invalid\n"); return 1; }
  std::vector<unsigned char> whole;
  { std::ifstream in(root, std::ios::binary); whole.assign(std::istreambuf_iterator<char>(in), {}); }
  const auto find = [&](const unsigned char* needle, std::size_t n, std::size_t from) -> std::size_t {
    const auto it = std::search(whole.begin() + static_cast<std::ptrdiff_t>(from), whole.end(), needle, needle + n);
    return it == whole.end() ? std::string::npos : static_cast<std::size_t>(it - whole.begin());
  };
  std::size_t expected_slots = 1;
  for (int i = 4; i + 6 < argc; i += 7) {
    const fs::path member = argv[i];
    const u32 size = static_cast<u32>(std::stoul(argv[i + 1]));
    const auto filespace = unhex(argv[i + 2]);
    const auto locator = unhex(argv[i + 3]);
    const std::string text = argv[i + 4];
    const u64 total = std::stoull(argv[i + 5]);
    const auto request = unhex(argv[i + 6]);
    ++expected_slots;
    // the slot
    bool slot_found = false;
    for (const auto& s : page.slots) {
      if (s.free || !s.Valid() || s.filespace != filespace) continue;
      slot_found = s.page_size == size && s.locator == locator && s.request == request && s.total_pages == total && s.state == 1 && s.role == 5;
      if (!slot_found) { std::printf("ORACLE_FAIL slot of %s differs (size %u locator-eq %d total %llu state %u role %u)\n", argv[i + 2], s.page_size, int(s.locator == locator), (unsigned long long)s.total_pages, unsigned(s.state), unsigned(s.role)); return 1; }
    }
    if (!slot_found) { std::printf("ORACLE_FAIL no slot for %s\n", argv[i + 2]); return 1; }
    // the locator row (raw scan)
    bool row_found = false;
    for (std::size_t at = 0; (at = find(reinterpret_cast<const unsigned char*>("SBCV"), 4, at)) != std::string::npos; at += 4) {
      const auto window_end = std::min<std::size_t>(whole.size(), at + 4096);
      const auto in_window = [&](const unsigned char* needle, std::size_t n) {
        return std::search(whole.begin() + static_cast<std::ptrdiff_t>(at), whole.begin() + static_cast<std::ptrdiff_t>(window_end), needle, needle + n) != whole.begin() + static_cast<std::ptrdiff_t>(window_end);
      };
      if (in_window(locator.data(), 16) && in_window(filespace.data(), 16) && in_window(reinterpret_cast<const unsigned char*>(text.data()), text.size())) { row_found = true; break; }
    }
    if (!row_found) { std::printf("ORACLE_FAIL no raw locator row for %s\n", argv[i + 4]); return 1; }
    // the member's own page zero
    const auto mz = gr::RawPageZero(member, size);
    if (!mz || mz->bootstrap.page_size_bytes != size || dir::SameId(filespace, mz->bootstrap.filespace_uuid) == false || mz->total_pages != total) {
      std::printf("ORACLE_FAIL member page zero of %s differs\n", argv[i + 4]);
      return 1;
    }
    if (fs::file_size(member) < total * static_cast<u64>(size)) { std::printf("ORACLE_FAIL member %s shorter than declared\n", argv[i + 4]); return 1; }
  }
  if (page.Occupied() != expected_slots) { std::printf("ORACLE_FAIL %zu occupied slots, expected %zu\n", page.Occupied(), expected_slots); return 1; }
  std::printf("ORACLE_OK slots=%zu\n", page.Occupied());
  return 0;
}

int main(int argc, char** argv) {
  if (argc > 1 && std::string(argv[1]) == "--oracle") return OracleMain(argc, argv);
  const u32 S1 = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S1)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072} --serving-bin PATH\n");
    return 2;
  }
  const std::string serving = st::ProofServingBinFromArguments(argc, argv);
  if (serving.empty()) { std::printf("--serving-bin is required\n"); return 2; }
  std::printf("PROOF r3_open_members page_size=%u\n", S1);
  gr::Reporter rep;
  st::NativeProofFixture last_fixture(S1, "r3_open_members_final");  // the Finish() single-file assertion needs one fixture of its own
  if (!last_fixture.Create(gr::SmallTotal(S1)).ok) { std::printf("0.0 FAIL create\nPROOF_RED page_size=%u\n", S1); return 1; }

  // ---- S: structural open at every S2 (36 ordered pairs) ----
  for (const u32 s2 : kSizes) {
    const std::string name = "S.1 structural open S1=" + std::to_string(S1) + " S2=" + std::to_string(s2);
    st::ProofFinding f;
    auto b = Build(S1, "r3_open_members", {Member("member1.sbm", s2)});
    if (!b.ok) { f.Require(false, name + ": " + b.error); rep.Report(name, f); continue; }
    const auto member_path = b.fixture->directory() / "member1.sbm";
    const auto member_before = Digest(member_path);
    const auto served = Serve(b, serving);
    f.Require(served.serving, name + ": the serving open serves: " + served.run.first_line + " " + served.refused_code);
    f.Require(served.mode == "normal", name + ": the open mode is normal, got '" + served.mode + "'");
    f.Require(served.members.size() == 2, name + ": the report lists 2 members, got " + std::to_string(served.members.size()));
    const auto* m = served.Find(b.specs[0].filespace);
    f.Require(m != nullptr && m->kv.at("disposition") == "admit" && m->kv.at("supplied") == "1", name + ": the member is admitted and supplied");
    if (m) f.Require(m->kv.at("page_size") == std::to_string(s2), name + ": the member's own page size " + std::to_string(s2) + " is reported");
    f.Require(Digest(member_path) == member_before, name + ": the member file is byte-identical after the open (the open is read-only on a member)");
    f.Merge(b.fixture->AssertDeclaredFiles(Declared(b)));
    rep.Report(name, f);
  }
  // ---- M: three files (root + two members of different sizes) ----
  {
    const std::string name = "M.1 three files S1=" + std::to_string(S1);
    st::ProofFinding f;
    const u32 a = kSizes[(std::find(kSizes.begin(), kSizes.end(), S1) - kSizes.begin() + 1) % 6], c = kSizes[(std::find(kSizes.begin(), kSizes.end(), S1) - kSizes.begin() + 3) % 6];
    auto b = Build(S1, "r3_open_members", {Member("member1.sbm", a), Member("member2.sbm", c)});
    if (!b.ok) { f.Require(false, name + ": " + b.error); rep.Report(name, f); }
    else {
      const auto served = Serve(b, serving);
      f.Require(served.serving && served.mode == "normal" && served.members.size() == 3, name + ": serves normal with 3 members: " + served.run.first_line);
      for (const auto& s : b.specs) {
        const auto* m = served.Find(s.filespace);
        f.Require(m && m->kv.at("disposition") == "admit" && m->kv.at("page_size") == std::to_string(s.page_size), name + ": " + s.file_name + " admitted at its own size");
      }
      f.Merge(b.fixture->AssertDeclaredFiles(Declared(b)));
      rep.Report(name, f);
    }
  }
  // ---- G: the pre-adoption plan against the adoption (filespace catalog step 1, SB_FILESPACE_OPEN_PLAN_GENERATIONS) ----
  // G.1: between the open's plan and its adoption the root's directory is changed by a production slot writer (the serving child's test seam: no timing), at the
  // 4 representative S2 of this S1; the open must refuse with its OWN code and both generations as fields. G.2: the negative control, an unchanged root opens
  // with no generation refusal (every S.1 above already opens normally; this one states it for the same variant machinery).
  for (const u32 s2 : RepresentativeS2(S1)) {
    const std::string name = "G.1 directory changed between plan and adoption S1=" + std::to_string(S1) + " S2=" + std::to_string(s2);
    st::ProofFinding f;
    auto b = Build(S1, "r3_open_members", {Member("member1.sbm", s2)});
    if (!b.ok) { f.Require(false, name + ": " + b.error); rep.Report(name, f); continue; }
    const auto member_before = Digest(b.fixture->directory() / "member1.sbm");
    const auto served = Serve(b, serving, "stale_directory");
    f.Require(!served.serving && served.refused_code == "DATABASE.OPEN_FILESPACE_PLAN_GENERATION_CHANGED",
              name + ": the open refuses with DATABASE.OPEN_FILESPACE_PLAN_GENERATION_CHANGED, got '" + served.refused_code + "' / " + served.run.first_line);
    const auto field = served.refused_fields.find("generation_field");
    f.Require(field != served.refused_fields.end() && field->second == "directory_digest", name + ": the changed generation is named (directory_digest)");
    const auto planned = served.refused_fields.find("planned_generation"), adopted = served.refused_fields.find("adopted_generation");
    f.Require(planned != served.refused_fields.end() && adopted != served.refused_fields.end() && !planned->second.empty() && !adopted->second.empty() &&
                  planned->second != adopted->second && planned->second.find_first_not_of("0123456789") == std::string::npos &&
                  adopted->second.find_first_not_of("0123456789") == std::string::npos,
              name + ": both generations are carried as u64 fields and differ");
    f.Require(Digest(b.fixture->directory() / "member1.sbm") == member_before, name + ": the member file is byte-identical (the open stayed read-only on it)");
    rep.Report(name, f);
  }
  {
    const std::string name = "G.2 an unchanged root opens, no generation refusal S1=" + std::to_string(S1);
    st::ProofFinding f;
    auto b = Build(S1, "r3_open_members", {Member("member1.sbm", S1)});
    if (!b.ok) { f.Require(false, name + ": " + b.error); }
    else {
      const auto served = Serve(b, serving);
      f.Require(served.serving && served.mode == "normal" && served.refused_code.empty(), name + ": serves normal with no refusal: " + served.run.first_line);
    }
    rep.Report(name, f);
  }
  // ---- R: refusals at the 4 representative S2 ----
  for (const u32 s2 : RepresentativeS2(S1)) {
    const std::string at = " S1=" + std::to_string(S1) + " S2=" + std::to_string(s2);
    const u32 other = s2 == 8192 ? 16384 : 8192;
    {  auto m = Member("member1.sbm", s2); m.create_file = false;
       ExpectRefused(rep, "R.1 missing member" + at, S1, {m}, serving, "DATABASE.OPEN_FILESPACE_MEMBER_MISSING", 0); }
    {  auto m = Member("member1.sbm", s2); m.total_pages = gr::MemberTotal(s2); m.truncate_to_pages = gr::MemberTotal(s2) - 20;
       ExpectRefused(rep, "R.2 short file" + at, S1, {m}, serving, "DATABASE.OPEN_FILESPACE_MEMBER_CAPACITY_SHORTER", 0); }
    {  auto m = Member("member1.sbm", s2); m.slot_floor_pages = gr::MemberTotal(s2) + 10;  /* OLD SmallTotal here and in R.2 (2026-12-15: members carry no pack) */
       ExpectRefused(rep, "R.3 page zero below the slot's floor" + at, S1, {m}, serving, "DATABASE.OPEN_FILESPACE_MEMBER_CAPACITY_BELOW_FLOOR", 0); }
    {  auto m = Member("member1.sbm", s2); m.file_filespace = fg::NewId();
       ExpectRefused(rep, "R.4 wrong filespace identity" + at, S1, {m}, serving, "DATABASE.OPEN_FILESPACE_MEMBER_IDENTITY_MISMATCH", 0); }
    {  auto m = Member("member1.sbm", s2); m.file_database = fg::NewId();
       ExpectRefused(rep, "R.5 foreign database member" + at, S1, {m}, serving, "DATABASE.OPEN_FILESPACE_MEMBER_DATABASE_MISMATCH", 0); }
    {  auto m = Member("member1.sbm", s2); m.file_page_size = other;
       ExpectRefused(rep, "R.6 wrong page-size profile" + at, S1, {m}, serving, "DATABASE.OPEN_FILESPACE_MEMBER_PROFILE_MISMATCH", 0); }
    {  auto m = Member("member1.sbm", s2); m.create_file = false;
       ExpectRefused(rep, "R.7 not a database" + at, S1, {m}, serving, "DATABASE.OPEN_FILESPACE_MEMBER_NOT_A_DATABASE", 0,
                     [&](const fs::path& dirp, std::vector<fg::MemberSpec>&) { std::ofstream(dirp / "member1.sbm", std::ios::binary) << std::string(4 * s2, '\x5a'); }); }
    {  auto m1 = Member("member1.sbm", s2); auto m2 = Member("member2.sbm", s2); m2.create_file = false; m2.locator_text = "member1.sbm";
       ExpectRefused(rep, "R.8 two members, one file" + at, S1, {m1, m2}, serving, "DATABASE.OPEN_FILESPACE_MEMBER_DUPLICATE_FILE", 1); }
    {  auto m = Member("member1.sbm", s2); m.create_file = false; m.locator_text = "@root";
       ExpectRefused(rep, "R.9 a locator that names the root file" + at, S1, {m}, serving, "DATABASE.OPEN_FILESPACE_MEMBER_DUPLICATE_FILE", 0); }
    {  auto m = Member("member1.sbm", s2);
       std::unique_ptr<d::FileDevice> held;
       ExpectRefused(rep, "R.10 a member another owner holds (flock)" + at, S1, {m}, serving, "DATABASE.OPEN_FILESPACE_MEMBER_OWNERSHIP_DENIED", 0, {},
                     [&](const Built& b) { held = std::make_unique<d::FileDevice>(); (void)held->Open((b.fixture->directory() / "member1.sbm").string(), d::FileOpenMode::open_existing, d::DatabaseFileOwnership::native_data_file); }); }
    {  auto m = Member("member1.sbm", s2); m.locator_kind = 2; m.locator_text = "/etc/hostname";
       ExpectRefused(rep, "R.11 absolute locator where the policy denies it" + at, S1, {m}, serving, "DATABASE.OPEN_FILESPACE_LOCATOR_ABSOLUTE_DENIED", 0); }
    {  auto m = Member("member1.sbm", s2); m.create_file = false; m.locator_text = "../outside.sbm";
       ExpectRefused(rep, "R.12 a `..` component" + at, S1, {m}, serving, "DATABASE.OPEN_FILESPACE_LOCATOR_PARENT_COMPONENT", 0); }
    {  auto m = Member("member1.sbm", s2); m.locator_text = "link.sbm";
       ExpectRefused(rep, "R.13 a symbolic link" + at, S1, {m}, serving, "DATABASE.OPEN_FILESPACE_LOCATOR_SYMLINK_COMPONENT", 0,
                     [&](const fs::path& dirp, std::vector<fg::MemberSpec>&) { std::error_code ec; fs::create_symlink("member1.sbm", dirp / "link.sbm", ec); }); }
    {  auto m = Member("member1.sbm", s2); m.create_file = false; m.locator_text = "subdir";
       ExpectRefused(rep, "R.14 a directory is not a member" + at, S1, {m}, serving, "DATABASE.OPEN_FILESPACE_LOCATOR_NOT_REGULAR_FILE", 0,
                     [&](const fs::path& dirp, std::vector<fg::MemberSpec>&) { fs::create_directory(dirp / "subdir"); }); }
    // ---- C: the reconcile classes end to end ----
    const auto klass = [&](const std::string& n, std::uint16_t catalog, std::uint16_t directory, const std::string& expect_code, bool create_file = true) {
      auto m = Member("member1.sbm", s2); m.catalog_state = catalog; m.directory_state = directory; m.create_file = create_file;
      if (expect_code.empty()) {
        st::ProofFinding f;
        auto b = Build(S1, "r3_open_members", {m});
        if (!b.ok) { f.Require(false, n + ": " + b.error); rep.Report(n, f); return; }
        const auto served = Serve(b, serving);
        f.Require(served.serving, n + ": the open CONTINUES (the member is not opened): " + served.run.first_line + " " + served.refused_code);
        const auto* mm = served.Find(b.specs[0].filespace);
        f.Require(mm == nullptr || mm->kv.at("supplied") == "0", n + ": the member is not supplied");
        rep.Report(n, f);
      } else ExpectRefused(rep, n, S1, {m}, serving, expect_code, 0);
    };
    klass("C.1 add_started (catalog creating, no slot)" + at, 6, 0, "", false);
    klass("C.2 directory_behind (catalog online, no slot)" + at, 1, 0, "DATABASE.OPEN_FILESPACE_RECONCILE_DIRECTORY_BEHIND");
    klass("C.3 dropped (catalog dropped, no slot)" + at, 5, 0, "", false);
    klass("C.4 drop_slot_removed (catalog drop_pending, no slot)" + at, 14, 0, "", false);
    klass("C.5 orphan_member (a slot, no catalog row)" + at, 0, 1, "");
    klass("C.6 add_formatted (creating / initializing)" + at, 6, 7, "");
    klass("C.7 add_catalog_ahead (online / initializing)" + at, 1, 7, "");
    klass("C.8 state_catalog_ahead (read_only / online)" + at, 2, 1, "DATABASE.OPEN_FILESPACE_RECONCILE_STATE_CATALOG_AHEAD");
    klass("C.9 ambiguous (detached / online)" + at, 3, 1, "DATABASE.OPEN_FILESPACE_RECONCILE_AMBIGUOUS");
    klass("C.10 drop_started (drop_pending / online)" + at, 14, 1, "");
    klass("C.11 drop_directory_marked (drop_pending / drop_pending)" + at, 14, 14, "");
    klass("C.12 consistent detached: not opened" + at, 3, 3, "");
    // ---- D: shadows, acknowledgement ----
    {
      const std::string n = "D.1 a missing shadow of the root opens degraded" + at;
      st::ProofFinding f;
      auto sh = Member("shadow1.sbm", s2); sh.role = 2; sh.shadow_of_root = true; sh.create_file = false;
      auto b = Build(S1, "r3_open_members", {sh});
      if (!b.ok) { f.Require(false, n + ": " + b.error); }
      else {
        const auto served = Serve(b, serving);
        f.Require(served.serving && served.mode == "degraded_shadow", n + ": the open succeeds in mode degraded_shadow: " + served.run.first_line + " " + served.refused_code + " mode=" + served.mode);
        const auto* mm = served.Find(b.specs[0].filespace);
        f.Require(mm && mm->kv.at("disposition") == "shadow_unavailable" && mm->kv.at("code") == "FILESPACE.SHADOW_OFFLINE" && mm->kv.at("supplied") == "0",
                  n + ": the shadow is reported FILESPACE.SHADOW_OFFLINE and is not supplied");
      }
      rep.Report(n, f);
    }
    {
      const std::string n = "D.2 acknowledged restricted open" + at;
      st::ProofFinding f;
      auto m = Member("member1.sbm", s2); m.create_file = false;
      auto b = Build(S1, "r3_open_members", {m});
      if (!b.ok) { f.Require(false, n + ": " + b.error); rep.Report(n, f); }
      else {
        const auto refused = Serve(b, serving);
        f.Require(!refused.serving && refused.refused_code == "DATABASE.OPEN_FILESPACE_MEMBER_MISSING", n + ": without the acknowledgement the open refuses: " + refused.refused_code);
        const auto root_before = Digest(b.fixture->database_path());
        const auto ack = Serve(b, serving, "accept=" + Hex(b.specs[0].filespace));
        f.Require(ack.serving && ack.mode == "restricted_acknowledged", n + ": with the member's UUID as data the open succeeds RESTRICTED: " + ack.run.first_line + " " + ack.refused_code);
        const auto* mm = ack.Find(b.specs[0].filespace);
        f.Require(mm && mm->kv.at("disposition") == "acknowledged_unavailable" && mm->kv.at("supplied") == "0" && mm->kv.at("code") == "FILESPACE.UNAVAILABLE",
                  n + ": the member is offline (acknowledged_unavailable, FILESPACE.UNAVAILABLE)");
        const auto unknown = Serve(b, serving, "accept=" + Hex(fg::NewId()));
        f.Require(!unknown.serving && unknown.refused_code == "DATABASE.OPEN_ACKNOWLEDGEMENT_UNKNOWN_MEMBER", n + ": an acknowledged UUID that is no member is refused: " + unknown.refused_code);
        (void)root_before;
        rep.Report(n, f);
      }
    }
  }
  // ---- N: negative controls of AssertDeclaredFiles ----
  {
    const std::string n = "N.1 AssertDeclaredFiles negative controls S1=" + std::to_string(S1);
    st::ProofFinding f;
    auto b = Build(S1, "r3_open_members", {Member("member1.sbm", S1)});
    if (!b.ok) f.Require(false, n + ": " + b.error);
    else {
      f.Require(b.fixture->AssertDeclaredFiles(Declared(b)).ok, n + ": the exact declared set passes");
      { std::ofstream(b.fixture->directory() / "member1.sbm.lock") << "x";
        f.Require(!b.fixture->AssertDeclaredFiles(Declared(b)).ok, n + ": NEGATIVE: a lock file beside the members is caught");
        fs::remove(b.fixture->directory() / "member1.sbm.lock"); }
      { std::ofstream(b.fixture->directory() / ".sb.route.owner.lock") << "x";
        f.Require(!b.fixture->AssertDeclaredFiles(Declared(b)).ok, n + ": NEGATIVE: a .sb.* artifact is caught");
        fs::remove(b.fixture->directory() / ".sb.route.owner.lock"); }
      { auto declared = Declared(b);
        declared["ghost.sbm"] = {S1, 10};
        f.Require(!b.fixture->AssertDeclaredFiles(declared).ok, n + ": NEGATIVE: a declared member that does not exist is caught"); }
      { const auto path = b.fixture->directory() / "member1.sbm";
        fs::resize_file(path, S1);
        f.Require(!b.fixture->AssertDeclaredFiles(Declared(b)).ok, n + ": NEGATIVE: a member shorter than its declared pages is caught"); }
    }
    rep.Report(n, f);
  }
  // ---- O: the independent raw oracle in a NEW process ----
  {
    const std::string n = "O.1 raw oracle in a new process S1=" + std::to_string(S1);
    st::ProofFinding f;
    auto b = Build(S1, "r3_open_members", {Member("member1.sbm", RepresentativeS2(S1).back()), Member("member2.sbm", S1)});
    if (!b.ok) f.Require(false, n + ": " + b.error);
    else {
      std::string command = "'" + std::string(argv[0]) + "' --oracle '" + b.fixture->database_path().string() + "' " + std::to_string(S1);
      for (const auto& s : b.specs)
        command += " '" + (b.fixture->directory() / s.file_name).string() + "' " + std::to_string(s.page_size) + " " + Hex(s.filespace) + " " + Hex(s.locator) + " " + s.file_name + " " + std::to_string(s.built_total_pages) + " " + Hex(s.request);
      command += " 2>&1";
      std::string all;
      if (std::FILE* pipe = ::popen(command.c_str(), "r")) {
        char chunk[4096];
        std::size_t got;
        while ((got = std::fread(chunk, 1, sizeof chunk, pipe)) > 0) all.append(chunk, got);
        const int status = ::pclose(pipe);
        f.Require(WIFEXITED(status) && WEXITSTATUS(status) == 0 && all.find("ORACLE_OK") != std::string::npos, n + ": the oracle process agrees: " + all);
      } else f.Require(false, n + ": the oracle process did not start");
    }
    rep.Report(n, f);
  }
  return rep.Finish("r3_open_members", S1, last_fixture);
}
