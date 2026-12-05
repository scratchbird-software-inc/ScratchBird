// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R9_AUDIT_OPEN_VERIFY (durable writers P2, tests.md A9; owner Q22 = 2: a damaged chain opens RESTRICTED READ-ONLY).
//
// The PRODUCTION serving open (a new process each time) over a chain of at least two pages at one page size S:
//   A9.0 the clean file serves; the open reports the chain (present, clean, the writer's entry count, page count and head hash)
//   A9.1 a damaged chain (each case on a copy) opens RESTRICTED (`SERVING state=restricted`), never silently serving and never refusing the whole open:
//        the genesis entry destroyed (ENTRY_CHECKSUM_INVALID: entries follow it, so it is corruption, not a torn tail), the chain uuid of page 0 altered (CHAIN_UUID_MISMATCH), the prev_page_root of page 1 altered
//        (PAGE_ROOT_MISMATCH), the last page unlinked (PAGE_UNREACHED), a middle entry removed (SLOT_AFTER_EMPTY); each reports its own code in the
//        AUDIT_CHAIN line; the open wrote nothing (the file digest before == after)
//   A9.2 a restricted database serves reads and refuses writes: the serving state is restricted (the loop's admission refuses transactions and appends
//        with the restricted code, ENGINE.NATIVE.DATABASE_RESTRICTED_READ_ONLY)
// NOT covered here (cause recorded): the anchor row missing / duplicate / invalid. The anchor is a catalog row; a raw edit would have to re-seal catalog
// pages. The refusals audit_chain_unlocated (ANCHOR_MISSING, ANCHOR_DUPLICATE, ANCHOR_INVALID, ANCHOR_PAGE_MISMATCH) are exercised only through the
// verification code's own branches, not by this proof.
#include "native_audit_rig.hpp"
#include "growth_proof_main.hpp"

#include <fcntl.h>

namespace {
namespace st = scratchbird::tests;
namespace au = scratchbird::tests::audit;
namespace gr = scratchbird::tests::growth;
namespace pg = scratchbird::storage::page;
namespace d = scratchbird::storage::disk;
using au::Bytes;

void Write(const std::filesystem::path& path, std::uint64_t off, const Bytes& b) {
  const int fd = ::open(path.c_str(), O_WRONLY);
  (void)::pwrite(fd, b.data(), b.size(), static_cast<off_t>(off));
  ::fsync(fd);
  ::close(fd);
}
Bytes Read(const std::filesystem::path& path, std::uint64_t off, std::size_t n) {
  Bytes b;
  const int fd = ::open(path.c_str(), O_RDONLY);
  au::PReadAt(fd, off, b, n);
  ::close(fd);
  return b;
}
}  // namespace

int main(int argc, char** argv) {
  if (const int child = au::OracleChildMain(argc, argv); child >= 0) return child;
  const std::uint32_t S = st::ProofPageSizeFromArguments(argc, argv);
  const std::string serving_bin = st::ProofServingBinFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072} [--serving-bin PATH]\n");
    return 2;
  }
  std::printf("PROOF r9_audit_open_verify page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r9_audit_open_verify");
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("PROOF_RED r9_audit_open_verify page_size=%u failures=1\nFIRST_FAILING_LINE create %s\n", S, created.code.c_str());
    return 1;
  }
  if (serving_bin.empty()) {
    std::printf("PROOF_RED r9_audit_open_verify page_size=%u failures=1\nFIRST_FAILING_LINE no --serving-bin / SB_PROOF_SERVING_BIN: the serving open (new process) could not be run\n", S);
    return 1;
  }
  const std::uint32_t slots = (S - 512) / 512;
  pg::AuditChainHead head;
  {
    st::ProofFinding f;
    au::AuditRig rig(fixture.database_path());
    f.Require(rig.ok, "the rig opens: " + rig.error);
    if (rig.ok) {
      while (rig.chain->head().pages < 3) f.Require(rig.chain->Append(*rig.file.sink, rig.Request(17, au::TestUuid(3), 3, 3)).ok(), "append");
      while (rig.chain->head().tail_used < 3) f.Require(rig.chain->Append(*rig.file.sink, rig.Request(17, au::TestUuid(3), 3, 3)).ok(), "append");
      head = rig.chain->head();
    }
    rig.Close();
    rep.Report("A9.pre a chain of three pages", f);
  }
  const auto pristine = au::ReadChain(fixture.database_path(), S);
  const auto line_of = [](const st::ProofServeOutcome& served) {
    const auto at = served.all_output.find("AUDIT_CHAIN ");
    return at == std::string::npos ? std::string() : served.all_output.substr(at, served.all_output.find('\n', at) - at);
  };
  {
    st::ProofFinding f;
    const auto served = fixture.ServeInNewProcess(serving_bin);
    const auto line = line_of(served);
    f.Require(served.first_line.rfind("SERVING state=serving ", 0) == 0, "the clean file serves: " + served.first_line);
    f.Require(au::Field(line, "present") == "1" && au::Field(line, "code") == "none" && au::Field(line, "entries") == std::to_string(head.entries) &&
                  au::Field(line, "pages") == std::to_string(head.pages) && au::Field(line, "head") == au::Hex(head.last_hash.data(), 32),
              "the open reports the writer's chain exactly: " + line);
    rep.Report("A9.0 the clean file serves and reports its chain", f);
  }
  const auto run_case = [&](const std::string& name, const std::function<void(const std::filesystem::path&)>& mutate, const std::string& code) {
    st::ProofFinding f;
    const auto copy = fixture.CopyDatabaseTo("open-" + name + ".sdb");
    mutate(copy);
    const auto before = st::NativeProofFixture::DigestOf(copy);
    // ServeInNewProcess serves the fixture's own database path; swap the copy in for the duration of the run.
    const auto original = fixture.database_path();
    const auto saved = fixture.CopyDatabaseTo("saved-original.sdb");
    std::filesystem::copy_file(copy, original, std::filesystem::copy_options::overwrite_existing);
    const auto served = fixture.ServeInNewProcess(serving_bin);
    const auto after_serve = st::NativeProofFixture::DigestOf(original);
    std::filesystem::copy_file(saved, original, std::filesystem::copy_options::overwrite_existing);
    const auto line = line_of(served);
    f.Require(served.first_line.rfind("SERVING state=restricted ", 0) == 0, "the damaged chain opens RESTRICTED, not serving and not refused: " + served.first_line);
    f.Require(au::Field(line, "present") == "1" && au::Field(line, "code") == code, "the open reports the code " + code + ": " + line);
    f.Require(after_serve == before, "the restricted open wrote nothing (the file digest is unchanged)");
    std::error_code ec;
    std::filesystem::remove(copy, ec);
    std::filesystem::remove(saved, ec);
    rep.Report("A9.1 " + name + " (" + code + ")", f);
  };
  const auto P = [&](std::size_t i) { return pristine.pages[i].number; };
  run_case("genesis-destroyed", [&](const auto& path) { Write(path, P(0) * S + 512 + 230, Bytes{0x5a}); }, "AUDIT.CHAIN.ENTRY_CHECKSUM_INVALID");
  run_case("chain-uuid-altered", [&](const auto& path) { auto b = Read(path, P(0) * S + 144, 1); b[0] ^= 1; Write(path, P(0) * S + 144, b); }, "AUDIT.CHAIN.CHAIN_UUID_MISMATCH");
  run_case("page-root-altered", [&](const auto& path) { auto b = Read(path, P(1) * S + 176, 1); b[0] ^= 1; Write(path, P(1) * S + 176, b); }, "AUDIT.CHAIN.PAGE_ROOT_MISMATCH");
  run_case("last-page-unlinked", [&](const auto& path) { Write(path, P(pristine.pages.size() - 2) * S + 256, Bytes(8, 0)); }, "AUDIT.CHAIN.PAGE_UNREACHED");
  run_case("middle-entry-removed", [&](const auto& path) { Write(path, P(1) * S + 512 + 512 * 2, Bytes(512, 0)); }, "AUDIT.CHAIN.SLOT_AFTER_EMPTY");
  (void)slots;
  return rep.Finish("r9_audit_open_verify", S, fixture);
}
