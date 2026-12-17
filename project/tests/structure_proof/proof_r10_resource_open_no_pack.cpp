// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R10_RESOURCE_OPEN_NO_PACK (collation in the database, owner 2026-12-15 Q1).
//
// The open loads the resource artifacts from the DATABASE, never from the seed pack. At one page size S:
//   N.1 the pack is copied into a private directory and the PRODUCTION create is given that copy as the server's resource pack root
//   N.2 the copy is then RENAMED AWAY (it no longer exists at the path the create read)
//   N.3 the PRODUCTION serving open, in a new process, serves the file; the resources it loaded from the file (the 142 artifacts of the pack's admitted image, the
//       compiled Unicode tables) are what the engine's text-resource lookup returns
//   N.4 the same serving open under strace (-f, every file syscall): no syscall names the pack copy (neither its old nor its new path) and
//       no file under any "initial-resource-pack" directory is opened
// The served process is resource_proof_served_child.hpp (the production StartHostedEngine, no resource pack root configured).
// Shared-code limit: strace sees system calls only (a mapped file read through an earlier descriptor would not be named twice).
#include "growth_proof_main.hpp"
#include "native_database_create_fixture.hpp"
#include "resource_proof_served_child.hpp"

#include <fstream>
#include <sstream>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
std::string Run(const std::string& command, int* status) {
  std::string out;
  std::FILE* pipe = ::popen((command + " 2>&1").c_str(), "r");
  if (!pipe) { *status = -1; return out; }
  char chunk[4096];
  std::size_t got;
  while ((got = std::fread(chunk, 1, sizeof chunk, pipe)) > 0) out.append(chunk, got);
  const int raw = ::pclose(pipe);
  *status = WIFEXITED(raw) ? WEXITSTATUS(raw) : 128;
  return out;
}
std::string Field(const std::string& text, const std::string& key) {
  const auto at = text.find(" " + key + "=");
  if (at == std::string::npos) return {};
  const auto from = at + key.size() + 2;
  return text.substr(from, text.find_first_of(" \n", from) - from);
}
}  // namespace

int main(int argc, char** argv) {
  if (argc >= 3 && std::string_view(argv[1]) == "child") return st::resource_proof::ServedChild(argv[2]);
  const std::uint32_t S = st::ProofPageSizeFromArguments(argc, argv);
  const std::string self = argv[0];
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,...,131072}\n");
    return 2;
  }
  std::printf("PROOF r10_resource_open_no_pack page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r10_resource_open_no_pack");
  // The pack copy lives OUTSIDE the fixture directory (which must hold only the database file).
  const auto pack_home = fixture.directory().parent_path() / (fixture.directory().filename().string() + "-pack");
  std::error_code ec;
  std::filesystem::remove_all(pack_home, ec);
  std::filesystem::create_directories(pack_home);
  const auto copy = pack_home / "initial-resource-pack-copy";
  const auto moved = pack_home / "renamed-away";
  {
    st::ProofFinding f;
    std::filesystem::copy(st::DefaultNativeFixtureResourcePackRoot(), copy, std::filesystem::copy_options::recursive, ec);
    f.Require(!ec, "the pack copies: " + ec.message());
    st::NativeFixtureCreateRequest request;
    request.path = fixture.database_path();
    request.page_size = S;
    request.database_name = "structure_proof";
    request.resource_seed_pack_root = copy.string();
    const auto made = st::CreateNativeFixtureDatabase(request);
    f.Require(made.ok, "the production create with the copied pack: " + made.diagnostic_code + " " + made.diagnostic_detail);
    rep.Report("N.1 create from a private copy of the pack", f);
    if (!made.ok) {
      std::filesystem::remove_all(pack_home, ec);
      return rep.Finish("r10_resource_open_no_pack", S, fixture);
    }
  }
  {
    st::ProofFinding f;
    std::filesystem::rename(copy, moved, ec);
    f.Require(!ec && !std::filesystem::exists(copy), "the copy is renamed away");
    rep.Report("N.2 the pack is gone from the path the create read", f);
  }
  {
    st::ProofFinding f;
    int status = 0;
    const auto out = Run("'" + self + "' child '" + fixture.database_path().string() + "'", &status);
    const auto at = out.find("RESOURCES ");
    const auto line = at == std::string::npos ? out.substr(0, 400) : " " + out.substr(at, out.find('\n', at) - at) + " ";
    f.Require(status == 0 && Field(line, "present") == "1" && Field(line, "artifacts") == "142" && Field(line, "tables") == "1" &&
                  Field(line, "lookup_ok") == "1" && Field(line, "lookup_table") == "1",
              "the open loaded the 142 admitted artifacts and compiled the tables from the file: " + line);
    f.Note(line);
    rep.Report("N.3 the serving open loads the resources from the database", f);
  }
  {
    st::ProofFinding f;
    int status = 0;
    (void)Run("command -v strace", &status);
    f.Require(status == 0, "strace is installed (the check cannot run without it)");
    if (status == 0) {
      const auto log = pack_home / "open.strace";
      const auto out = Run("strace -f -qq -e trace=%file -o '" + log.string() + "' '" + self + "' child '" +
                               fixture.database_path().string() + "'",
                           &status);
      f.Require(status == 0 && out.find("RESOURCES present=1 ") != std::string::npos, "the traced open serves: " + out.substr(0, 400));
      std::ifstream in(log);
      std::string line;
      std::size_t lines = 0, named = 0, opened = 0;
      while (std::getline(in, line)) {
        ++lines;
        if (line.find(pack_home.string()) != std::string::npos) { ++named; f.Require(false, "a syscall names the pack copy: " + line); }
        if ((line.find("open(") != std::string::npos || line.find("openat(") != std::string::npos || line.find("openat2(") != std::string::npos) &&
            line.find("initial-resource-pack/") != std::string::npos) {
          ++opened;
          f.Require(false, "a pack file is opened: " + line);
        }
      }
      f.Require(lines > 0, "strace recorded the open's file syscalls");
      f.Note("file syscalls " + std::to_string(lines) + ", naming the copy " + std::to_string(named) + ", pack files opened " + std::to_string(opened));
      std::filesystem::remove(log, ec);
    }
    rep.Report("N.4 strace: the open reads no seed-pack file", f);
  }
  std::filesystem::remove_all(pack_home, ec);
  return rep.Finish("r10_resource_open_no_pack", S, fixture);
}
