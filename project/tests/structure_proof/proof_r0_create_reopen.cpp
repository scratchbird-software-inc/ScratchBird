// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R0_CREATE_REOPEN (structure-proof ladder rung 0, owner 2026-12-01).
//
// Rung 0 at ONE page size S (registered once per size by sb_add_structure_proof; S arrives as
// `--page-size N` and SB_PROOF_PAGE_SIZE). Everything goes through NativeProofFixture(S): the
// production native create at S for the first filespace, the production open discovery, and the
// server's serving open in a new process.
//
//   R0.1 create + header/filespace-0 verification: the file's own bytes (preamble, common header,
//        root list, every root page) read with the repo's page codecs; page size recorded == S.
//        Q32: the file's own catalog rows hold the cluster schema (+5 children), local scope.
//   R0.2 single file: the directory holds ONLY the database file after create, after open
//        discovery and after the serving open; no other file (kAllowedExtraFiles is empty).
//   R0.3 close/reopen byte-identical: the database sha256 after create == after an open
//        discovery == after a serving open in a new process (the open never writes), and the
//        second open reports the same facts as the first.
//   R0.4 refusal of an invalid page 0 (mutations of a COPY): flipped magic, flipped preamble
//        digest byte, wrong page size field (digest recomputed), an unregistered size (12288) in
//        the preamble, a flipped byte in the root directory, truncation to a non-multiple,
//        truncation inside page zero; each refused with its exact code and detail, the file
//        unchanged by the refusal; a create at an unregistered size is refused.
//
// A size the production create refuses (4096 today) makes the proof FAIL with the engine's exact
// refusal code printed as the cause. It is never skipped and its assertions are never changed to
// let it pass. OLD: native_serving_test.cpp (ServePageSize) and native_create_lifecycle_api_test.cpp
// each proved parts of this at five sizes in hand-copied loops; they stay; this adds 4096 and the
// shared fixture.

#include "native_proof_fixture.hpp"

#include "filespace_bootstrap.hpp"
#include "hash_digest.hpp"
#include "native_database_open_discovery.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
namespace st = scratchbird::tests;
namespace d = scratchbird::storage::disk;
namespace db = scratchbird::storage::database;
namespace p = scratchbird::core::platform;

int failures = 0;
std::string first_failure;

void Report(const std::string& rung, const st::ProofFinding& finding) {
  for (const auto& note : finding.notes) std::printf("  note %s: %s\n", rung.c_str(), note.c_str());
  if (finding.ok) {
    std::printf("%s PASS\n", rung.c_str());
    return;
  }
  for (const auto& failure : finding.failures) {
    std::printf("%s FAIL %s\n", rung.c_str(), failure.c_str());
    if (first_failure.empty()) first_failure = rung + " " + failure;
    ++failures;
  }
}

void Fail(const std::string& rung, const std::string& what) {
  st::ProofFinding finding;
  finding.Require(false, what);
  Report(rung, finding);
}

bool FlipByteInFile(const fs::path& path, std::uint64_t offset) {
  const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
  if (fd < 0) return false;
  unsigned char byte = 0;
  bool ok = ::pread(fd, &byte, 1, static_cast<off_t>(offset)) == 1;
  byte ^= 0x5a;
  ok = ok && ::pwrite(fd, &byte, 1, static_cast<off_t>(offset)) == 1 && ::fsync(fd) == 0;
  ::close(fd);
  return ok;
}

bool PatchBytes(const fs::path& path, std::uint64_t offset, const std::vector<unsigned char>& bytes) {
  const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
  if (fd < 0) return false;
  const bool ok = ::pwrite(fd, bytes.data(), bytes.size(), static_cast<off_t>(offset)) == static_cast<ssize_t>(bytes.size()) && ::fsync(fd) == 0;
  ::close(fd);
  return ok;
}

// Rewrites the preamble's page_size_bytes (offset 8) and recomputes its sha256 (bytes 0..103 -> 104..135), so the
// refusal that follows is the profile check, not the digest check.
bool PatchPreamblePageSize(const fs::path& path, std::uint32_t new_size) {
  std::vector<unsigned char> preamble(136, 0);
  const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
  if (fd < 0) return false;
  bool ok = ::pread(fd, preamble.data(), preamble.size(), 0) == static_cast<ssize_t>(preamble.size());
  for (int i = 0; i < 4; ++i) preamble[8 + i] = static_cast<unsigned char>((new_size >> (8 * i)) & 0xff);
  const auto digest = scratchbird::core::hash::ComputeSha256Digest(reinterpret_cast<const p::byte*>(preamble.data()), 104);
  ok = ok && digest.ok();
  if (ok) std::memcpy(preamble.data() + 104, digest.digest.data(), 32);
  ok = ok && ::pwrite(fd, preamble.data(), preamble.size(), 0) == static_cast<ssize_t>(preamble.size()) && ::fsync(fd) == 0;
  ::close(fd);
  return ok;
}

struct Expected {
  const char* code;
  const char* detail;
};

// One mutation: a fresh copy of the good file is mutated, opened through the production discovery, and must be refused
// with exactly `expected`; the refusal must leave the mutated file's bytes unchanged.
template <class Mutate>
void RefusalCase(const st::NativeProofFixture& fixture, const std::string& id, const std::string& file_name, Expected expected, Mutate&& mutate) {
  st::ProofFinding finding;
  const auto copy = fixture.CopyDatabaseTo(file_name);
  if (!mutate(copy)) {
    Fail("R0.4 " + id, "the mutation could not be applied");
    return;
  }
  const auto digest_before = st::NativeProofFixture::DigestOf(copy);
  const auto found = db::DiscoverNativeDatabaseAtPath(copy.string());
  finding.Require(!found.ok(), "the mutated file was accepted by the production open (it must be refused)");
  finding.Require(found.code == expected.code && found.detail == expected.detail,
                  "refusal is code=" + found.code + " detail=" + found.detail + ", expected code=" + expected.code + " detail=" + expected.detail);
  finding.Require(!digest_before.empty() && st::NativeProofFixture::DigestOf(copy) == digest_before, "the refusal left the mutated file byte-identical (sha256)");
  finding.Note("refusal " + id + ": code=" + found.code + " detail=" + found.detail);
  std::error_code ignored;
  fs::remove(copy, ignored);
  Report("R0.4 " + id, finding);
}

}  // namespace

int main(int argc, char** argv) {
  const std::uint32_t page_size = st::ProofPageSizeFromArguments(argc, argv);
  const std::string serving_bin = st::ProofServingBinFromArguments(argc, argv);
  bool known = false;
  for (const auto size : st::kProofPageSizes) known = known || size == page_size;
  if (!known) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072} [--serving-bin PATH]\n");
    return 2;
  }
  std::printf("PROOF r0_create_reopen page_size=%u%s\n", page_size, page_size == 4096 ? " (tentative size)" : "");

  st::NativeProofFixture fixture(page_size, "r0_create_reopen");

  // ---- R0.1 create at S (production path) ---------------------------------------------------------------------
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("R0.1 FAIL the production create refused page size %u: code=%s detail=%s\n", page_size, created.code.c_str(), created.detail.c_str());
    std::printf("PROOF_RED page_size=%u cause=%s:%s\n", page_size, created.code.c_str(), created.detail.c_str());
    // The remaining rungs need a database; the cause is recorded above and the proof stays red.
    st::NativeProofFixture other(12288, "r0_create_reopen");
    const auto refused = other.Create();
    st::ProofFinding unregistered;
    unregistered.Require(!refused.ok && refused.code == "DATABASE.CREATE_PAGE_SIZE_UNSUPPORTED",
                         "a create at the unregistered size 12288 is refused with DATABASE.CREATE_PAGE_SIZE_UNSUPPORTED, got ok=" +
                             std::to_string(refused.ok) + " code=" + refused.code);
    Report("R0.4 create-unregistered-size", unregistered);
    return 1;
  }
  Report("R0.1 create+header+filespace0", fixture.AssertStructureInsideFile());
  Report("R0.1 cluster-schema-present (Q32)", fixture.AssertClusterSchemaPresent());

  // ---- R0.2 single file ---------------------------------------------------------------------------------------
  const auto digest_after_create = fixture.DatabaseDigest();
  {
    auto finding = fixture.AssertSingleFile();
    finding.Require(!digest_after_create.empty(), "the database file can be hashed");
    Report("R0.2 single-file after create", finding);
  }

  // ---- R0.3 open, close, reopen: byte-identical ---------------------------------------------------------------
  const auto first_open = fixture.Open();
  {
    st::ProofFinding finding;
    finding.Require(first_open.ok, "the production open discovery accepts the created file: " + first_open.code + " " + first_open.detail);
    finding.Require(fixture.DatabaseDigest() == digest_after_create, "an open discovery left the file byte-identical");
    const auto second_open = fixture.Open();
    finding.Require(second_open.ok, "the second open discovery accepts the file");
    if (first_open.ok && second_open.ok) {
      const auto& a = *first_open.page_zero;
      const auto& b = *second_open.page_zero;
      finding.Require(a.bootstrap.database_uuid == b.bootstrap.database_uuid && a.bootstrap.filespace_uuid == b.bootstrap.filespace_uuid &&
                          a.total_pages == b.total_pages && a.roots.size() == b.roots.size() && a.page_generation == b.page_generation &&
                          a.root_set_generation == b.root_set_generation,
                      "the second open reports the same database, filespace, capacity, generations and roots as the first");
    }
    finding.Require(fixture.DatabaseDigest() == digest_after_create, "the reopen left the file byte-identical");
    if (!serving_bin.empty()) {
      const auto served = fixture.ServeInNewProcess(serving_bin);
      finding.Require(served.exit_status == 0 && served.first_line.rfind("SERVING state=serving ", 0) == 0,
                      "the production serving open (new process) reaches SERVING with exit 0: status=" + std::to_string(served.exit_status) + " " +
                          served.first_line);
      finding.Require(served.first_line.find(" page_size=" + std::to_string(page_size) + " ") != std::string::npos,
                      "the serving open reports page_size=" + std::to_string(page_size) + ": " + served.first_line);
      finding.Require(fixture.DatabaseDigest() == digest_after_create, "serving + Restart + shutdown left the file byte-identical");
    } else {
      finding.Require(false, "no --serving-bin / SB_PROOF_SERVING_BIN: the serving open (new process) could not be run");
    }
    Report("R0.3 open-close-reopen byte-identical", finding);
    auto after = fixture.AssertSingleFile();
    Report("R0.2 single-file after open+serve", after);
  }

  // ---- R0.4 refusals --------------------------------------------------------------------------------------------
  if (first_open.ok) {
    // OLD (until 2026-12-01): every case below expected the one code DATABASE.OPEN_NOT_A_VALID_DATABASE and differed only in the
    // detail string.  NEW (owner rule: one distinct code per cause): each cause asserts its own DATABASE.OPEN_* code.
    RefusalCase(fixture, "flipped-magic", "bad_magic.sdb", {"DATABASE.OPEN_BOOTSTRAP_FRAMING_INVALID", "bootstrap:invalid_framing"},
                [](const fs::path& path) { return FlipByteInFile(path, 0); });
    RefusalCase(fixture, "flipped-preamble-digest-range", "bad_digest.sdb", {"DATABASE.OPEN_BOOTSTRAP_DIGEST_MISMATCH", "bootstrap:digest_mismatch"},
                [](const fs::path& path) { return FlipByteInFile(path, 20); });
    RefusalCase(fixture, "wrong-registered-page-size-field", "wrong_size.sdb", {"DATABASE.OPEN_PAGE_PROFILE_UNSUPPORTED", "bootstrap:unsupported_page_profile"},
                [&](const fs::path& path) { return PatchPreamblePageSize(path, page_size == 8192 ? 16384 : 8192); });
    RefusalCase(fixture, "unregistered-page-size-field", "unregistered_size.sdb", {"DATABASE.OPEN_PAGE_PROFILE_UNSUPPORTED", "bootstrap:unsupported_page_profile"},
                [](const fs::path& path) { return PatchPreamblePageSize(path, 12288); });
    // The root directory starts after the 4096 preamble + 128 common + 256 family header bytes (page-zero body).
    RefusalCase(fixture, "flipped-root-directory-byte", "bad_root_dir.sdb", {"DATABASE.OPEN_PAGE_ZERO_INTEGRITY_MISMATCH", "page_zero:integrity_mismatch"},
                [](const fs::path& path) { return FlipByteInFile(path, 4096 + 128 + 256 + 8); });
    RefusalCase(fixture, "truncated-non-multiple", "short_by_100.sdb", {"DATABASE.OPEN_PAGE_ZERO_CAPACITY_INVALID", "page_zero:invalid_capacity"},
                [&](const fs::path& path) {
                  std::error_code error;
                  fs::resize_file(path, fs::file_size(path) - 100, error);
                  return !error;
                });
    RefusalCase(fixture, "truncated-inside-page-zero", "short_page_zero.sdb", {"DATABASE.OPEN_BOOTSTRAP_UNREADABLE", "bootstrap:io_failure"},
                [](const fs::path& path) {
                  std::error_code error;
                  fs::resize_file(path, 2048, error);
                  return !error;
                });
    {
      st::NativeProofFixture other(12288, "r0_create_reopen");
      const auto refused = other.Create();
      st::ProofFinding finding;
      finding.Require(!refused.ok && refused.code == "DATABASE.CREATE_PAGE_SIZE_UNSUPPORTED",
                      "a create at the unregistered size 12288 is refused with DATABASE.CREATE_PAGE_SIZE_UNSUPPORTED, got ok=" +
                          std::to_string(refused.ok) + " code=" + refused.code);
      finding.Note("refusal create-unregistered-size: code=" + refused.code + " detail=" + refused.detail);
      Report("R0.4 create-unregistered-size", finding);
    }
    // The good file is still the good file after every mutation was made on copies.
    st::ProofFinding finding;
    finding.Require(fixture.DatabaseDigest() == digest_after_create, "the original file is unchanged after the refusal cases");
    Report("R0.4 original-unchanged", finding);
    Report("R0.2 single-file at the end (mutation copies removed)", fixture.AssertSingleFile());
  }

  std::printf("PROOF_%s page_size=%u failures=%d\n", failures == 0 ? "GREEN" : "RED", page_size, failures);
  if (failures != 0) std::printf("FIRST_FAILING_LINE %s\n", first_failure.c_str());
  return failures == 0 ? 0 : 1;
}
