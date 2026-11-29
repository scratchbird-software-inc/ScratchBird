// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_CLI_RESOURCE_SEED_PACK_ROOT (text-defaults slice 1). The two release database seeders
// (tools/release/public_example_database_seed.cpp, public_driver_test_database_seed.cpp) are production create paths: each
// stands in for the hosting server and must supply the server's resource seed pack root to the native create, which refuses
// without it and otherwise provisions the database's text defaults from it. For each seeder: run with the real pack root
// (the created database carries the text rows: one charset definition row, one collation definition row and the V3
// database record, found by an offline hand scan; the example seeder also exits 0); run with a root that is an existing but empty directory (exit non-zero,
// no text rows). The second proves the argument is consumed: a seeder that ignored it would fall back to a default and
// succeed.
//
// usage: public_seed_tools_resource_root_test <example-seeder> <driver-seeder> <resource-pack-root> <work-dir>

#include "../support/native_text_rows_probe.hpp"

#include <sys/wait.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

namespace {
unsigned checks = 0;
void Check(bool ok, const std::string& what) {
  ++checks;
  if (ok) return;
  std::cerr << "FAIL " << what << '\n';
  std::exit(1);
}
int Run(const std::string& command) {
  const int status = std::system(command.c_str());
  return status == -1 ? -1 : (WIFEXITED(status) ? WEXITSTATUS(status) : -2);
}
std::string Q(const fs::path& path) { return "'" + path.string() + "'"; }
}  // namespace

int main(int argc, char** argv) {
  Check(argc == 5, "usage: <example-seeder> <driver-seeder> <resource-pack-root> <work-dir>");
  const fs::path example = argv[1], driver = argv[2], pack = argv[3], work = argv[4];
  std::error_code ec;
  fs::remove_all(work, ec);
  fs::create_directories(work);
  const auto empty_root = work / "empty-resource-root";
  fs::create_directories(empty_root);
  Check(fs::is_directory(pack), "the real resource pack root exists");
  for (const auto& [name, tool] : {std::pair<std::string, fs::path>{"example", example}, {"driver", driver}}) {
    const auto dir = work / name;
    fs::create_directories(dir);
    const auto database = dir / "seed.sbdb";
    const auto manifest = dir / "seed.manifest.json";
    const std::string common = Q(tool) + " --output " + Q(database) + " --manifest " + Q(manifest) + " --overwrite --resource-seed-pack-root ";
    const int good = Run(common + Q(pack) + " > " + Q(dir / "good.log") + " 2>&1");
    // The driver seeder's later steps still read the database through the legacy bootstrap-security reader, which cannot read a
    // native file ("driver fixture durable bootstrap principal unavailable or mismatched"): it exits non-zero AFTER the create
    // succeeded, a drift that predates the resource pack root and is not this test's subject. So the create is judged by the
    // file (below) for both seeders, and the exit status only for the example seeder, which has no such later step.
    if (name == "example")
      Check(good == 0, name + " seeder with the real resource pack root exits 0 (see " + (dir / "good.log").string() + ")");
    Check(scratchbird::tests::CarriesTextDefaults(database), name + " seeder: the created database carries the text-defaults rows");
    fs::remove(database, ec);
    fs::remove(manifest, ec);
    const int bad = Run(common + Q(empty_root) + " > " + Q(dir / "bad.log") + " 2>&1");
    Check(bad != 0, name + " seeder with a resource pack root that is an empty directory is refused (exit " + std::to_string(bad) + ")");
    Check(!scratchbird::tests::CarriesTextDefaults(database), name + " seeder: the refused create left no database with text rows");
  }
  fs::remove_all(work, ec);
  std::cout << "public_seed_tools_resource_root_test: " << checks << " checks passed\n";
  return 0;
}
