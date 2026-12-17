// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_CLI_NATIVE_BOOTSTRAP (owner Q254 = 1, 2026-11-16). The shared
// SBsql/SBsec bootstrap, end to end, on the native create: current-process
// ownership, the first principal's password from protected stdin, the default
// policy pack. Afterwards the path names exactly one file, it is discovered as
// a native database (first block, then page zero: the stated page count, one
// filespace), the receipt identities are engine identities, and a second
// bootstrap on the same path refuses without touching the file. Refusals: a
// short password, an unknown language, a missing policy pack.
// SB_CLI_MINTED_SERVICE_PASSWORD (owner Q267 = 2, 2026-11-18; Q274, 2026-11-19):
// the service principal's credential is derived inside the engine (database
// UUID XOR a stored seed) and never returned; the CLI reads no second password
// and prints none. (Was: both passwords from protected stdin, with refusals for
// a missing and for a short service password; then a password in the receipt.)
// SB_CLI_NATIVE_BOOTSTRAP_GRAMMAR (owner Q268 = 1): the request carries no
// metric policy files any more. SB_CLI_RESOURCE_SEED_PACK_ROOT: NEW, it does
// carry the resource seed pack root again (used, not stored): the native create
// refuses without it; this test proves the create succeeds through the explicit
// root and through the default derivation, carries the text-defaults rows, and
// is refused (nothing created) when no root is given or derivable.
// (OLD: "no resource seed pack root".)

#include "first_principal_bootstrap.hpp"
#include "native_database_open_discovery.hpp"
#include "uuid.hpp"
#include "../../../tests/support/native_text_rows_probe.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {
namespace cli = scratchbird::cli;
namespace db = scratchbird::storage::database;
namespace d = scratchbird::storage::disk;
namespace fs = std::filesystem;
unsigned checks = 0;
void Check(bool ok, const std::string& what) {
  ++checks;
  if (ok) return;
  std::cerr << "FAIL " << what << '\n';
  std::exit(1);
}

constexpr std::uint64_t kTotalPages = 512u + 3719u;  // 2026-12-15 sizing (see the request below)

cli::FirstPrincipalBootstrapRequest Request(const fs::path& database) {
  cli::FirstPrincipalBootstrapRequest request;
  request.explicit_embedded_mode = true;
  request.ownership = cli::EmbeddedCreationOwnership::kCurrentProcess;
  request.principal_name = "qa_admin";
  request.database_path = database.string();
  request.policy_seed_pack_root = SB_BOOTSTRAP_POLICY_PACK_ROOT;
  // SB_CLI_RESOURCE_SEED_PACK_ROOT. NEW: the server's resource seed pack, which the native create reads the database's text
  // defaults from and refuses to create without (DATABASE.CREATE_RESOURCE_PACK_REQUIRED). OLD: not set; this test then
  // failed with exactly that refusal.
  request.resource_seed_pack_root = SB_BOOTSTRAP_SEED_PACK_ROOT;
  request.password_source = cli::FirstPrincipalBootstrapPasswordSource::kProtectedStdin;
  request.database_name = "qa native database";
  request.language_tag = "en";
  // NEW (2026-12-15, sizing): 512 + the stored resource pack's measured content extent at 16384 (3719 pages). OLD: 512.
  request.total_pages = kTotalPages;
  request.service_principal_name = "node_service";
  return request;
}

cli::FirstPrincipalBootstrapResult Run(const cli::FirstPrincipalBootstrapRequest& request,
                                       const std::string& stdin_text, std::string* out_text) {
  std::istringstream in(stdin_text);
  std::ostringstream out;
  const auto result = cli::RunFirstPrincipalBootstrap(request, in, out);
  if (out_text) *out_text = out.str();
  return result;
}

// Set or clear an environment variable for one scope, restoring the previous value.
class EnvScope {
 public:
  EnvScope(const char* name, const char* value) : name_(name) {
    if (const char* old = std::getenv(name)) previous_ = old;
    had_ = std::getenv(name) != nullptr;
    if (value != nullptr) ::setenv(name, value, 1); else ::unsetenv(name);
  }
  ~EnvScope() {
    if (had_) ::setenv(name_, previous_.c_str(), 1); else ::unsetenv(name_);
  }
 private:
  const char* name_;
  std::string previous_;
  bool had_ = false;
};

std::vector<std::string> Entries(const fs::path& dir) {
  std::vector<std::string> names;
  for (const auto& entry : fs::directory_iterator(dir)) names.push_back(entry.path().filename().string());
  return names;
}
}  // namespace

int main(int argc, char** argv) {
  // SB_CLI_RESOURCE_SEED_PACK_ROOT: the child mode of the "nothing derivable" check: one create with no resource pack root
  // given, reporting the CLI's result; run from a copy of this binary where no packaged layout sits beside it.
  if (argc == 3 && std::string(argv[1]) == "--no-root") {
    auto request = Request(fs::path(argv[2]));
    request.resource_seed_pack_root.clear();
    std::istringstream in("CorrectHorse-Battery-Staple-77\n");
    std::ostringstream out;
    const auto result = cli::RunFirstPrincipalBootstrap(request, in, out);
    std::cout << "NO_ROOT_RESULT ok=" << (result.ok ? 1 : 0) << " code=" << result.diagnostic_code << '\n';
    return 0;
  }
  std::string name = (fs::temp_directory_path() / "sb_cli_native_bootstrap.XXXXXX").string();
  Check(::mkdtemp(name.data()) != nullptr, "fixture directory");
  const fs::path root = name;
  const auto database = root / "qa.sdb";
  // Q267 = 2: one password, the first principal's. (Was: a second line,
  // "Service-Secret-Rotated-Later-88", for the service principal.)
  const std::string passwords = "CorrectHorse-Battery-Staple-77\n";

  std::string text;
  const auto created = Run(Request(database), passwords, &text);
  Check(created.ok, "native bootstrap creates: " + created.diagnostic_code);
  Check(created.creation_handoff_ready && !created.committed_with_warning, "the handoff is ready, no warning");
  Check(Entries(root) == std::vector<std::string>{"qa.sdb"}, "exactly one file: the database");
  for (const auto* id : {&created.database_uuid, &created.filespace_uuid, &created.principal_uuid,
                         &created.service_principal_uuid, &created.construction_transaction_uuid}) {
    const auto parsed = scratchbird::core::uuid::ParseUuid(*id);
    Check(parsed.ok() && scratchbird::core::uuid::IsEngineIdentityUuid(parsed.value),
          "receipt identity is an engine identity: " + *id);
  }
  Check(created.policy_generation == 0, "the native receipt carries no policy generation (not faked)");
  // SB_CLI_MINTED_SERVICE_PASSWORD (Q274, 2026-11-19): the service principal is
  // provisioned; its password is derived inside the engine and never returned
  // or printed. (Was, Q267/Q276: the receipt's 16-byte password checked here:
  // no zero byte, no receipt identity, distinct per create.)
  Check(created.service_principal_provisioned, "the service principal is provisioned (no password returned)");
  const auto discovered = db::DiscoverNativeDatabaseAtPath(database.string());
  Check(discovered.ok(), "the file is a native database: " + discovered.code + " " + discovered.detail);
  Check(discovered.page_zero->bootstrap.page_size_bytes == 16384 && discovered.page_zero->total_pages == kTotalPages,
        "page zero states the bootstrap's page size and the requested page count");
  const auto database_uuid = scratchbird::core::uuid::ParseUuid(created.database_uuid);
  Check(database_uuid.ok() && discovered.page_zero->bootstrap.database_uuid == database_uuid.value,
        "page zero names the receipt's database");
  Check(fs::file_size(database) == kTotalPages * 16384u, "the file is exactly total_pages pages");
  // SB_CLI_RESOURCE_SEED_PACK_ROOT: the CLI create route succeeded AND the created database carries the text defaults: one
  // charset definition row, one collation definition row and the V3 database record that cites them.
  Check(scratchbird::tests::CarriesTextDefaults(database), "the CLI-created database carries the text-defaults rows (charset, collation, V3 record)");

  // A second bootstrap on the same path: refused before any file access.
  std::error_code ec;
  const auto size_before = fs::file_size(database, ec);
  const auto again = Run(Request(database), passwords, nullptr);
  Check(!again.ok && again.diagnostic_code == "BOOTSTRAP.AUTH_DB_ALREADY_OWNED", "existing path refused");
  Check(fs::file_size(database, ec) == size_before && Entries(root).size() == 1, "existing file untouched");

  // Refusals, each leaving the directory with only the first database.
  const auto other = root / "other.sdb";
  {
    const auto short_password = Run(Request(other), "short\n", nullptr);
    Check(!short_password.ok && short_password.diagnostic_code == "BOOTSTRAP.SYSARCH_PASSWORD_POLICY_INVALID",
          "first principal password policy");
    // Q267 = 2: no service password is read, so a second stdin line is
    // simply never consumed. (Was: a missing second line
    // BOOTSTRAP.AUTH_DB_INPUT_INVALID, a short one
    // BOOTSTRAP.SERVICE_PASSWORD_POLICY_INVALID.)
    const auto extra_line = Run(Request(root / "extra.sdb"), "CorrectHorse-Battery-Staple-77\nx\n", nullptr);
    Check(extra_line.ok && extra_line.service_principal_provisioned,
          "a second stdin line is not read as a service password (Q267 = 2): " + extra_line.diagnostic_code);
    std::error_code remove_ec;
    fs::remove(root / "extra.sdb", remove_ec);
    auto unknown_language = Request(other);
    unknown_language.language_tag = "tlh";
    const auto refused_language = Run(unknown_language, passwords, nullptr);
    Check(!refused_language.ok && refused_language.diagnostic_code == "BOOTSTRAP.LANGUAGE_UNKNOWN",
          "unknown language tag");
    auto no_pack = Request(other);
    no_pack.policy_seed_pack_root = (root / "no-such-pack").string();
    const auto refused_pack = Run(no_pack, passwords, nullptr);
    Check(!refused_pack.ok && refused_pack.diagnostic_code == "DATABASE.CREATE_POLICY_PACK_INVALID",
          "missing policy pack: " + refused_pack.diagnostic_code);
    auto no_pages = Request(other);
    no_pages.total_pages = 0;
    const auto refused_pages = Run(no_pages, passwords, nullptr);
    Check(!refused_pages.ok && refused_pages.diagnostic_code == "DATABASE.CREATE_TOTAL_PAGES_REQUIRED",
          "total pages required: " + refused_pages.diagnostic_code);
    Check(Entries(root) == std::vector<std::string>{"qa.sdb"}, "refusals created nothing");
  }
  // ---- SB_CLI_RESOURCE_SEED_PACK_ROOT: the resource pack root's routes ----
  {
    // (1) an explicit root that is not a pack: refused by the create, nothing created.
    auto no_resource = Request(other);
    no_resource.resource_seed_pack_root = (root / "no-such-resource-pack").string();
    const auto refused_resource = Run(no_resource, passwords, nullptr);
    // The engine's refusal of a root that is not a pack is today the generic DATABASE.CREATE_FAILED (no resource-pack-specific
    // stage code exists); asserted as it is, the file never created.
    Check(!refused_resource.ok && refused_resource.diagnostic_code == "DATABASE.CREATE_FAILED",
          "an explicit resource pack root that is not a pack is refused: " + refused_resource.diagnostic_code);
    Check(Entries(root) == std::vector<std::string>{"qa.sdb"}, "the resource pack refusal created nothing");

    // (2) no root given, environment cleared, current directory the empty fixture directory: the default derivation from the
    // running executable. In this build tree the executable sits in <output>/bin beside the staged
    // share/scratchbird/resources, so the packaged layout is found and the create succeeds with the text rows.
    const auto cwd_before = fs::current_path();
    EnvScope cleared("SCRATCHBIRD_RESOURCE_SEED_PACK_ROOT", nullptr);
    fs::current_path(root);
    auto no_root = Request(other);
    no_root.resource_seed_pack_root.clear();
    const auto self = fs::canonical("/proc/self/exe");
    const auto derived_here = cli::DeriveBootstrapResourceSeedPackRoot(self, fs::current_path());
    const auto beside = self.parent_path().parent_path() / "share/scratchbird/resources/seed-packs/initial-resource-pack";
    if (fs::is_directory(beside)) {
      Check(derived_here == beside.lexically_normal().string(), "the packaged layout beside the executable is derived: " + derived_here);
      const auto from_packaged = Run(no_root, passwords, nullptr);
      Check(from_packaged.ok, "no root given: the packaged default derivation supplies it: " + from_packaged.diagnostic_code);
      Check(scratchbird::tests::CarriesTextDefaults(other), "the database created through the packaged default carries the text-defaults rows");
      fs::remove(other, ec);
    }
    // (2b) nothing derivable: this same test binary, copied to a directory with no packaged layout beside it, run with the
    // environment SET TO A VALID PACK (OLD: cleared; NEW: the CLI ignores the environment, so a valid pack named there must
    // not rescue the create) in an empty current directory, is refused by the CLI before any file is created. (The standard
    // install locations are checked by the test itself: where one holds a pack, it is derived instead.)
    {
      bool system_pack_present = false;
      for (const char* system_root : {"/usr/share/scratchbird/resources", "/opt/ScratchBird/share/scratchbird/resources",
                                      "/opt/scratchbird/resources"})
        system_pack_present = system_pack_present || fs::is_directory(fs::path(system_root) / "seed-packs/initial-resource-pack");
      const auto lone = root / "lone";
      fs::create_directories(lone);
      const auto copy = lone / "sb_lone_bootstrap_probe";
      fs::copy_file(self, copy);
      const auto target = lone / "never.sdb";
      const std::string command = "cd '" + lone.string() + "' && SCRATCHBIRD_RESOURCE_SEED_PACK_ROOT='" + std::string(SB_BOOTSTRAP_SEED_PACK_ROOT) + "' '" + copy.string() +
                                  "' --no-root '" + target.string() + "' 2>&1";
      std::string output;
      if (FILE* pipe = ::popen(command.c_str(), "r")) {
        std::array<char, 512> chunk{};
        while (std::fgets(chunk.data(), static_cast<int>(chunk.size()), pipe) != nullptr) output += chunk.data();
        ::pclose(pipe);
      }
      if (!system_pack_present) {
        Check(output.find("NO_ROOT_RESULT ok=0 code=BOOTSTRAP.RESOURCE_SEED_PACK_ROOT_REQUIRED") != std::string::npos,
              "no root given, none derivable: refused by the CLI: " + output);
        Check(!fs::exists(target), "the missing-root refusal created no file");
      } else {
        Check(output.find("NO_ROOT_RESULT ok=1") != std::string::npos,
              "a standard install location holds a pack and the derivation finds it: " + output);
      }
      fs::remove_all(lone, ec);
    }

    // (3) OLD: no root given, the environment names the pack (the server's first derivation step): the create succeeded.
    // NEW: the CLI does not read the environment. A BAD environment path must not change the derivation: the packaged
    // default still supplies the root and the create succeeds (the valid-environment-must-not-rescue half is (2b)).
    if (fs::is_directory(beside)) {
      EnvScope bad("SCRATCHBIRD_RESOURCE_SEED_PACK_ROOT", (root / "absent-pack").string().c_str());
      const auto from_packaged_env_bad = Run(no_root, passwords, nullptr);
      Check(from_packaged_env_bad.ok, "a bad environment path is ignored; the packaged default supplies the root: " + from_packaged_env_bad.diagnostic_code);
      Check(scratchbird::tests::CarriesTextDefaults(other), "the database created with a bad environment present carries the text-defaults rows");
      fs::remove(other, ec);
    }
    // (4) the derivation's own order, in a scratch install layout.
    {
      const auto install = root / "install";
      const auto packaged = install / "share/scratchbird/resources/seed-packs/initial-resource-pack";
      fs::create_directories(packaged);
      fs::create_directories(install / "bin");
      const auto exe = install / "bin" / "sbsql";
      const auto pack_leaf = fs::path("seed-packs/initial-resource-pack");
      EnvScope none("SCRATCHBIRD_RESOURCE_SEED_PACK_ROOT", nullptr);
      Check(cli::DeriveBootstrapResourceSeedPackRoot(exe, root / "elsewhere") == packaged.lexically_normal().string(),
            "packaged layout: <install-root>/share/scratchbird/resources/seed-packs/initial-resource-pack, the root being bin's parent");
      const auto flat = root / "flat";  // an executable outside a bin directory: its own directory is the install root
      fs::create_directories(flat / "share/scratchbird/resources" / pack_leaf);
      Check(cli::DeriveBootstrapResourceSeedPackRoot(flat / "sbsql", root / "elsewhere") ==
                (flat / "share/scratchbird/resources" / pack_leaf).lexically_normal().string(),
            "packaged layout beside an executable that is not under bin");
      const auto tree = root / "tree";  // the source tree, found from the current directory
      fs::create_directories(tree / "project/resources" / pack_leaf);
      Check(cli::DeriveBootstrapResourceSeedPackRoot(root / "nowhere/sbsql", tree) ==
                (tree / "project/resources" / pack_leaf).lexically_normal().string(),
            "source-tree layout: <current-directory>/project/resources/seed-packs/initial-resource-pack");
      // OLD: "the environment wins over the packaged layout" and "an environment path that is not a directory is skipped".
      // NEW: the environment is not an input of the CLI derivation: neither a valid nor a bad path changes the result.
      {
        EnvScope named("SCRATCHBIRD_RESOURCE_SEED_PACK_ROOT", SB_BOOTSTRAP_SEED_PACK_ROOT);
        Check(cli::DeriveBootstrapResourceSeedPackRoot(exe, root) == packaged.lexically_normal().string(),
              "a valid environment path is IGNORED: the packaged layout is derived");
      }
      {
        EnvScope missing("SCRATCHBIRD_RESOURCE_SEED_PACK_ROOT", (root / "absent-pack").string().c_str());
        Check(cli::DeriveBootstrapResourceSeedPackRoot(exe, root) == packaged.lexically_normal().string(),
              "a bad environment path is IGNORED: the packaged layout is derived");
      }
    }
    fs::current_path(cwd_before);
  }
  Check(text.empty(), "protected stdin writes no prompt");
  fs::remove_all(root, ec);
  std::cout << "cli_first_principal_bootstrap_native_test: " << checks << " checks passed\n";
  return 0;
}
