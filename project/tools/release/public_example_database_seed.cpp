#include "../../src/core/uuid/uuid.hpp"
// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#include "database_lifecycle.hpp"
#include "../../tests/support/native_database_create_fixture.hpp"
#include "memory.hpp"
#include "uuid.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

namespace db = scratchbird::storage::database;
namespace memory = scratchbird::core::memory;
namespace uuid = scratchbird::core::uuid;
using scratchbird::core::platform::UuidKind;

constexpr scratchbird::core::platform::u64 kExampleCreationMillis = 1767225600000ull;
constexpr scratchbird::core::platform::u32 kExamplePageSize = 16384;

struct Args {
  std::filesystem::path output;
  std::filesystem::path manifest;
  std::filesystem::path resource_seed_pack_root;
  bool overwrite = false;
};

bool RemoveExampleDatabaseArtifacts(const std::filesystem::path& output) {
  const auto name = output.filename().string();
  if (name.empty() || name == "." || name == "..") {
    std::cerr << "example database output must name a file\n";
    return false;
  }
  try {
    if (std::filesystem::is_directory(output)) {
      std::cerr << "example database output is a directory\n";
      return false;
    }
    const auto parent = output.has_parent_path() ? output.parent_path()
                                                : std::filesystem::path(".");
    if (!std::filesystem::exists(parent)) return true;
    std::vector<std::filesystem::path> owned;
    for (const auto& entry : std::filesystem::directory_iterator(parent)) {
      const auto candidate = entry.path().filename().string();
      if (candidate == name || candidate.starts_with(name + ".sb.") ||
          candidate == name + ".dirty.manifest" || candidate == name + ".recovery.evidence")
        owned.push_back(entry.path());
    }
    for (const auto& artifact : owned) std::filesystem::remove_all(artifact);
    return true;
  } catch (const std::filesystem::filesystem_error& error) {
    std::cerr << "example database overwrite failed: " << error.what() << '\n';
    return false;
  }
}

void Usage() {
  std::cerr << "usage: public_example_database_seed --output PATH --manifest PATH "
               "--resource-seed-pack-root PATH [--overwrite]\n";
}

bool ParseArgs(int argc, char** argv, Args* args) {
  for (int i = 1; i < argc; ++i) {
    const std::string key = argv[i];
    if (key == "--overwrite") {
      args->overwrite = true;
      continue;
    }
    if (i + 1 >= argc) {
      return false;
    }
    const std::string value = argv[++i];
    if (key == "--output") {
      args->output = value;
    } else if (key == "--manifest") {
      args->manifest = value;
    } else if (key == "--resource-seed-pack-root") {
      args->resource_seed_pack_root = value;
    } else {
      return false;
    }
  }
  return !args->output.empty() && !args->manifest.empty() &&
         !args->resource_seed_pack_root.empty();
}

memory::AllocationPolicy ProductionMemoryPolicy() {
  memory::AllocationPolicy policy;
  policy.policy_name = "public_example_database_seed";
  policy.hard_limit_bytes = 128ull * 1024ull * 1024ull;
  policy.soft_limit_bytes = 96ull * 1024ull * 1024ull;
  policy.per_context_limit_bytes = 64ull * 1024ull * 1024ull;
  policy.page_buffer_pool_limit_bytes = 32ull * 1024ull * 1024ull;
  policy.track_allocations = true;
  policy.zero_memory_on_release = true;
  return policy;
}

bool ConfigureMemory() {
  const auto configured =
      memory::ConfigureDefaultMemoryManager(ProductionMemoryPolicy(),
                                            "public_example_database_seed_startup_policy");
  if (!configured.ok() || configured.fixture_mode) {
    std::cerr << "public example database seed memory configuration failed\n";
    return false;
  }
  return true;
}

// (MakeIdentity removed 2026-11-16: the native create mints every identity;
// SB_NATIVE_CREATE_TEST_FIXTURE.)

bool WriteManifest(const Args& args,
                   const scratchbird::core::platform::TypedUuid& database_uuid,
                   const scratchbird::core::platform::TypedUuid& filespace_uuid,
                   bool resource_seed_catalog_present) {
  std::filesystem::create_directories(args.manifest.parent_path());
  std::ofstream out(args.manifest, std::ios::trunc);
  if (!out) {
    std::cerr << "failed to open example database manifest: " << args.manifest << '\n';
    return false;
  }

  out << "{\n";
  out << "  \"example_database\": \"" << args.output.filename().string() << "\",\n";
  out << "  \"database_uuid\": \"" << uuid::UuidToString(database_uuid.value) << "\",\n";
  out << "  \"filespace_uuid\": \"" << uuid::UuidToString(filespace_uuid.value) << "\",\n";
  out << "  \"page_size\": " << kExamplePageSize << ",\n";
  out << "  \"creation_unix_epoch_millis\": " << kExampleCreationMillis << ",\n";
  out << "  \"resource_seed_catalog_present\": "
      << (resource_seed_catalog_present ? "true" : "false") << ",\n";
  out << "  \"cluster_execution\": \"no_cluster_fail_closed\",\n";
  out << "  \"authority\": {\n";
  out << "    \"database_identity\": \"engine_uuid\",\n";
  out << "    \"execution_surface\": \"storage_database_lifecycle_api\",\n";
  out << "    \"sql_text_authority\": false,\n";
  out << "    \"transaction_authority\": \"mga_inventory\"\n";
  out << "  }\n";
  out << "}\n";
  return static_cast<bool>(out);
}

}  // namespace

int main(int argc, char** argv) {
  Args args;
  if (!ParseArgs(argc, argv, &args)) {
    Usage();
    return EXIT_FAILURE;
  }

  if (!std::filesystem::exists(args.resource_seed_pack_root)) {
    std::cerr << "resource seed pack root is missing: " << args.resource_seed_pack_root << '\n';
    return EXIT_FAILURE;
  }
  if (std::filesystem::exists(args.output) && !args.overwrite) {
    std::cerr << "example database already exists: " << args.output << '\n';
    return EXIT_FAILURE;
  }
  // Explicit overwrite replaces the exact database and its owned sidecars;
  // stale publication records must not survive a new database identity.
  if (args.overwrite && !RemoveExampleDatabaseArtifacts(args.output))
    return EXIT_FAILURE;
  std::filesystem::create_directories(args.output.parent_path());

  if (!ConfigureMemory()) {
    return EXIT_FAILURE;
  }

  // SEARCH_KEY: SB_NATIVE_CREATE_TEST_FIXTURE (owner Q256 = 1, 2026-11-16 legacy
  // cut). The example database is the NATIVE single-file database, made
  // through the production native create. The engine mints the identities
  // (the fixed creation millis no longer seed them), takes the database name
  // as data and the server's policy pack; the resource seed pack has no native
  // counterpart (kept as an argument for the callers; checked to exist, not
  // consumed), and no legacy open follows the create (owner: no legacy open
  // path). `resource_seed_catalog_present` in the manifest is therefore false
  // until a native reader reports it; it is not faked.
  // (Was: CreateDatabaseFile legacy + OpenDatabaseFile.)
  scratchbird::tests::NativeFixtureCreateRequest request;
  request.path = args.output;
  request.database_name = "scratchbird_example";
  request.page_size = kExamplePageSize;
  request.bootstrap_principal_name = "example_owner";
  request.service_principal_name = "example_service";
  // SB_CLI_RESOURCE_SEED_PACK_ROOT (text-defaults slice 1). NEW: the --resource-seed-pack-root argument IS consumed: this
  // tool stands in for the hosting server and supplies the server's resource pack root to the native create, which
  // provisions the database's text defaults from it (and refuses without it). OLD: "kept as an argument for the callers,
  // checked to exist, not consumed", the fixture's compiled-in source-tree default then standing in.
  request.resource_seed_pack_root = args.resource_seed_pack_root.string();
  const auto created = scratchbird::tests::CreateNativeFixtureDatabase(request);
  if (!created.ok) {
    std::cerr << created.diagnostic_code << ':' << created.diagnostic_detail << '\n';
    return EXIT_FAILURE;
  }
  const scratchbird::core::platform::TypedUuid database_uuid{UuidKind::database, created.database_uuid};
  const scratchbird::core::platform::TypedUuid filespace_uuid{UuidKind::filespace, created.filespace_uuid};
  const bool resource_seed_catalog_present = false;

  if (!WriteManifest(args,
                     database_uuid,
                     filespace_uuid,
                     resource_seed_catalog_present)) {
    return EXIT_FAILURE;
  }

  std::cout << "public_example_database_seed=passed database="
            << args.output.filename().string() << '\n';
  return EXIT_SUCCESS;
}
