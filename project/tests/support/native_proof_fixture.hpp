// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once

// SEARCH_KEY: SB_NATIVE_PROOF_FIXTURE (structure-proof ladder rung 0, owner direction 2026-12-01).
//
// NativeProofFixture(S): the ONE way a structure proof obtains a database. It goes through the
// PRODUCTION native create (tests/support/native_database_create_fixture.hpp ->
// EngineCreateLifecycle, native format) at page size S for the FIRST filespace, opens it through the
// production open discovery (DiscoverNativeDatabaseAtPath) and, when given the serving binary, through
// the server's StartHostedEngine in a child process (the process gate binds a process permanently after
// one open, so every serving open is its own process). It owns the proof-wide guards:
//   (a) SINGLE FILE: the fixture directory holds exactly the database file (see kAllowedExtraFiles);
//   (b) STRUCTURE INSIDE THE FILE: page zero (preamble, common header, family header, root list) and
//       every root page are read from the file's own bytes with the repo's page codecs;
//   (c) the page size recorded in the file equals S.
// The fixture never repairs, skips or weakens: a size the production create refuses is reported with
// the engine's exact refusal code and the proof built on it stays RED with that code as its cause.
//
// OLD: the five-size native tests each carried their own create + listing + page-zero reads
// (native_serving_test.cpp ServePageSize, native_create_lifecycle_api_test.cpp, ...).
// NEW: those checks that are common to every proof live here once; the old tests stay as they are.

#include "filespace_page_zero.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace scratchbird::tests {

// The page sizes every structure proof is registered at. 8K..128K are the specification's five
// profiles (registries/filespace-page-size-profiles.yaml); 4096 is TENTATIVE (owner 2026-12-01): it is
// included in every proof and, while the production create refuses it, its proofs stay RED.
inline constexpr std::array<std::uint32_t, 6> kProofPageSizes{4096, 8192, 16384, 32768, 65536, 131072};

// Files that may exist in a fixture directory besides the database file, and why. EMPTY: the native
// data file is owned by an flock on its own descriptor (no lock file, no pid file; native_serving_test
// asserts the listing is exactly the data file while serving, native_*_strace.py assert 0 ".sb."
// syscalls and 0 lock files). A runtime file (pid, socket, lifecycle journal) belongs to the SERVER
// process, never to create/open of the database (owner 2026-12-01 Q22/Q23), so none is allowed here.
inline constexpr std::array<std::string_view, 0> kAllowedExtraFiles{};

// The page-zero root kinds, by what decides them (recorded, not decided here; questions.md Q4):
//   required by the code today (filespace_page_zero.cpp, online/read-only primary): 1..8
//   the Q4 recommendation: 1..8 + name trees 22, 23 + comment tree 24
//   the specification's primary_serving_required_kinds also lists 9 (checkpoint root, retired:
//   SB_DRIFT_PAGE_ZERO_CHECKPOINT_ROOT_REQUIRED)
inline constexpr std::array<std::uint16_t, 8> kCodeRequiredRootKinds{1, 2, 3, 4, 5, 6, 7, 8};
inline constexpr std::array<std::uint16_t, 3> kRecommendedExtraRootKinds{22, 23, 24};
// NEW (owner Q3 ratified 2026-12-01 "use your recommendations"): the required set is kinds 1-8 plus the name trees 22, 23 and the
// comment tree 24.  Kinds 10 (retention pin root) and 25 (session ledger root) are written by the create and NOT decided here
// (owner question; recorded, not asserted required).
// UPDATE (owner 2026-12-01): kinds 10 (retention pin root) and 25 (session ledger root) are required too.
inline constexpr std::array<std::uint16_t, 13> kRatifiedRequiredRootKinds{1, 2, 3, 4, 5, 6, 7, 8, 10, 22, 23, 24, 25};

struct ProofFinding {
  bool ok = true;
  std::vector<std::string> failures;   // in the order they were found: the first is the first failing line
  std::vector<std::string> notes;      // facts recorded, never failures (for the report)
  void Require(bool condition, std::string what) {
    if (!condition) {
      ok = false;
      failures.push_back(std::move(what));
    }
  }
  void Note(std::string what) { notes.push_back(std::move(what)); }
  void Merge(const ProofFinding& other) {
    ok = ok && other.ok;
    failures.insert(failures.end(), other.failures.begin(), other.failures.end());
    notes.insert(notes.end(), other.notes.begin(), other.notes.end());
  }
};

struct ProofCreateOutcome {
  bool ok = false;
  std::string code;     // the engine's refusal code, exactly (e.g. DATABASE.CREATE_PAGE_SIZE_UNSUPPORTED)
  std::string detail;   // the engine's refusal detail, exactly
};

struct ProofOpenOutcome {
  bool ok = false;
  std::string code;     // NativeOpenDiscovery refusal code, exactly
  std::string detail;   // bootstrap:<error> | page_zero:<error> | native_open_refused ...
  std::optional<storage::disk::FilespacePageZero> page_zero;
};

struct ProofServeOutcome {
  int exit_status = -1;
  std::string first_line;   // "SERVING state=serving ..." or "REFUSED code=..."
  std::string all_output;
};

struct ProofFileEntry {
  std::string name;
  bool regular = false;
  std::uint64_t bytes = 0;
  std::string sha256;       // empty for a non-regular entry
};

// SEARCH_KEY: SB_PROOF_SECURITY_ROWS (audit P4, test P1). The committed typed SECURITY rows of a production-created file (relation role 4), decoded with the typed
// native security codec: what a created file REALLY holds (principals, grants, memberships, agent bindings), measured, not assumed. Shared-code limit: the page reads
// and the record decode are the engine's own.
struct ProofSecurityRows {
  struct Principal {
    std::array<unsigned char, 16> id{};
    bool service = false, bootstrap = false, active = false;
    unsigned authority_class = 0;
  };
  struct Grant {
    std::array<unsigned char, 16> id{}, subject{}, member{}, parent{}, target{};
    unsigned grant_class = 0;     // 1 privilege, 2 role_membership, 3 group_membership, 4 agent_principal_binding
    unsigned subject_kind = 0, member_kind = 0, parent_kind = 0;
    unsigned right = 0;           // CatalogSecurityRight constant
    bool deny = false;
  };
  struct Role {
    std::array<unsigned char, 16> id{};
    bool active = false;
  };
  bool ok = false;
  std::string error;
  std::vector<Principal> principals;
  std::vector<Grant> grants;
  std::vector<Role> roles;
  std::size_t rows = 0, groups = 0;
};

// One database file in its own private directory under TMPDIR (the ctest policy exports a disk
// directory), removed with the fixture. Not copyable.
class NativeProofFixture {
 public:
  // `stem` names the proof in the directory name. Throws std::runtime_error if the directory cannot be made.
  NativeProofFixture(std::uint32_t page_size, std::string_view stem);
  NativeProofFixture(const NativeProofFixture&) = delete;
  NativeProofFixture& operator=(const NativeProofFixture&) = delete;
  ~NativeProofFixture();

  std::uint32_t page_size() const noexcept { return page_size_; }
  const std::filesystem::path& directory() const noexcept { return directory_; }
  const std::filesystem::path& database_path() const noexcept { return database_path_; }
  std::string database_file_name() const { return database_path_.filename().string(); }

  // The production native create at page_size() for the first filespace. total_pages 0: the native
  // tests' default (2048 at 8K, otherwise 512).
  ProofCreateOutcome Create(std::uint64_t total_pages = 0);

  // The production open discovery: opens the file read-only with native ownership, reads the first
  // block and the whole of page zero, closes. Never writes.
  ProofOpenOutcome Open() const;

  // The production serving open (StartHostedEngine, verification, Restart, clean shutdown) in a NEW
  // process: runs `<serving_bin> serve <database>`. serving_bin is sbsql_sblr_alignment_native_serving.
  ProofServeOutcome ServeInNewProcess(const std::string& serving_bin) const;
  // NEW (filespace catalog P3): the same with a serving variant argument (`accept=<hex32>,...`: the operator-acknowledged restricted open).
  ProofServeOutcome ServeInNewProcess(const std::string& serving_bin, const std::string& variant) const;

  // The directory's entries with size and sha256 (regular files).
  std::vector<ProofFileEntry> Listing() const;
  // sha256 of the database file as one string "bytes:hex" ("" if missing).
  std::string DatabaseDigest() const;
  // The same for any file: "bytes:hex", or "" if it cannot be read.
  static std::string DigestOf(const std::filesystem::path& path);

  // (a) After create/open/close the fixture directory holds ONLY the database file (kAllowedExtraFiles
  //     is empty), a regular file of total_pages * S bytes.
  ProofFinding AssertSingleFile() const;
  // NEW (filespace catalog P3, multi-file proofs): the directory holds EXACTLY the files the filespace directory declares: the root and each declared member
  // (`declared` = file name -> that member's own page size and declared total pages), each a regular file of a length that is a whole number of ITS OWN pages and
  // at least total_pages * own page size (a longer file is the ignorable growth tail, never shorter); nothing else: no lock, no tmp, no rename artifact, no .sb.*.
  // AssertSingleFile stays as it was (the one-file proofs).
  struct DeclaredFile {std::uint32_t page_size = 0;std::uint64_t total_pages = 0;};
  ProofFinding AssertDeclaredFiles(const std::map<std::string, DeclaredFile>& declared) const;
  // (b)+(c) Page zero and every root page read from the file's own bytes with the page codecs.
  ProofFinding AssertStructureInsideFile() const;
  // Q32 (SB_DRIFT_CLUSTER_SCHEMA_IN_EVERY_DATABASE): the file's own catalog rows, read read-only with the production visibility
  // reader (as native_name_resolve_test's offline read does), hold a schema named "cluster" of schema type cluster, local
  // authority scope, and the cluster-type schema count the production create writes (the cluster schema and its five children).
  ProofFinding AssertClusterSchemaPresent() const;
  // The same checks on any page-zero record already read (shared with the corruption proofs).
  static ProofFinding AssertHeaderRecord(const storage::disk::FilespacePageZero& zero, std::uint32_t expected_page_size);

  // audit P4 (test P1): the committed security rows of the created file, read read-only with the production visibility reader (see ProofSecurityRows).
  ProofSecurityRows ReadSecurityRows() const;
  // Raw access for the mutation proofs: copy the database file into a new file next to it.
  std::filesystem::path CopyDatabaseTo(std::string_view file_name) const;

 private:
  std::uint32_t page_size_;
  std::filesystem::path directory_;
  std::filesystem::path database_path_;
};

// "--page-size N" on the command line, else SB_PROOF_PAGE_SIZE in the environment; 0 if neither.
std::uint32_t ProofPageSizeFromArguments(int argc, char** argv);
// "--serving-bin PATH" on the command line, else SB_PROOF_SERVING_BIN; empty if neither.
std::string ProofServingBinFromArguments(int argc, char** argv);

}  // namespace scratchbird::tests
