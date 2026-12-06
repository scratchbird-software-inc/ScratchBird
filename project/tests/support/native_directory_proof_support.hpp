// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once
// SEARCH_KEY: SB_DIRECTORY_PROOF_SUPPORT (filespace catalog P2). Helpers shared by the proof_r3_directory_* proofs: the engine's chain reader over a file
// (the code under test, never the oracle), the serving open of ANY file in a new process, and the page-zero root lookup.
#include "careful_write.hpp"
#include "disk_device.hpp"
#include "filespace_page_zero.hpp"
#include "native_directory_oracle.hpp"
#include "native_filespace_directory.hpp"

#include <sys/wait.h>

#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace scratchbird::tests::directory {
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;

inline std::optional<d::FilespaceRootReference> DirectoryRoot(const d::FilespacePageZero& zero) {
  for (const auto& r : zero.roots)
    if (r.kind == 5) return r;
  return std::nullopt;
}

struct ChainOutcome {
  bool opened = false;
  pg::NativeDirectoryError error = pg::NativeDirectoryError::invalid_family;
  std::size_t pages = 0;
  std::vector<pg::NativeFilespaceDirectoryRecord> records;  // every record of the chain, sorted by filespace UUID
  std::uint64_t total_records_reported = 0;
  bool ok() const { return opened && error == pg::NativeDirectoryError::none; }
};
// The engine's complete directory read (page zero, then the chain from the kind-5 root) of the one file `path` as the one supplied member.
inline ChainOutcome ReadChain(const std::filesystem::path& path) {
  ChainOutcome out;
  d::FileDevice device;
  if (!device.Open(path.string(), d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok()) return out;
  const auto zero = d::ReadFilespacePageZeroFromOpenDevice(device, nullptr);
  if (!zero.ok()) return out;
  const auto root = DirectoryRoot(*zero.record);
  if (!root) return out;
  out.opened = true;
  const std::vector<d::NativeFilespaceDevice> devices{{zero.record->bootstrap.filespace_uuid, zero.record->bootstrap.page_size_profile_uuid, &device}};
  const auto chain = pg::ReadNativeFilespaceDirectoryFromOpenDevices(zero.record->bootstrap.database_uuid, devices, *root, 4u << 20);
  out.error = chain.error;
  if (!chain.ok()) return out;
  out.pages = chain.pages.size();
  for (const auto& page : chain.pages) {
    out.total_records_reported = page.directory->total_records;
    for (const auto& r : page.directory->records) out.records.push_back(r);
  }
  return out;
}

struct ServeResult {
  int exit_status = -1;
  std::string first_line;
  bool serving() const { return exit_status == 0 && first_line.rfind("SERVING", 0) == 0; }
};
// The production serving open (StartHostedEngine, verification, clean shutdown) of `path` in a NEW process.
inline ServeResult ServeFile(const std::string& serving_bin, const std::filesystem::path& path) {
  ServeResult out;
  const std::string command = "'" + serving_bin + "' serve '" + path.string() + "' 2>&1";
  std::FILE* pipe = ::popen(command.c_str(), "r");
  if (pipe == nullptr) return out;
  std::string all;
  char chunk[4096];
  std::size_t got;
  while ((got = std::fread(chunk, 1, sizeof chunk, pipe)) > 0) all.append(chunk, got);
  const int status = ::pclose(pipe);
  out.exit_status = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
  out.first_line = all.substr(0, all.find('\n'));
  return out;
}

inline const char* ErrorName(pg::NativeDirectoryError e) {
  using E = pg::NativeDirectoryError;
  switch (e) {
    case E::none: return "none"; case E::invalid_header: return "invalid_header"; case E::invalid_family: return "invalid_family";
    case E::invalid_record: return "invalid_record"; case E::invalid_reference: return "invalid_reference"; case E::invalid_integrity: return "invalid_integrity";
    case E::hash_failure: return "hash_failure"; case E::resource_exhausted: return "resource_exhausted"; case E::invalid_filespace: return "invalid_filespace";
    case E::binding_mismatch: return "binding_mismatch"; case E::chain_mismatch: return "chain_mismatch"; case E::io_failure: return "io_failure";
    case E::physical_extent_changed: return "physical_extent_changed"; case E::invalid_backing: return "invalid_backing";
    case E::sealed_image_unsupported: return "sealed_image_unsupported"; case E::slot_torn: return "slot_torn"; case E::duplicate_filespace: return "duplicate_filespace";
    case E::duplicate_locator: return "duplicate_locator"; case E::link_rewrite: return "link_rewrite"; case E::empty_directory: return "empty_directory";
    case E::slot_occupied: return "slot_occupied"; case E::slot_out_of_range: return "slot_out_of_range"; case E::slot_free: return "slot_free";
  }
  return "unknown";
}
inline bool SameId(const Id16& a, const core::platform::Uuid& b) {
  for (int i = 0; i < 16; ++i)
    if (a[i] != b.bytes[i]) return false;
  return true;
}
}  // namespace scratchbird::tests::directory
