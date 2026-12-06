// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
// SEARCH_KEY: SB_FS_LOCATOR_RESOLVER_TEST (filespace catalog P3; tests.md 1.3 resolver). The locator resolver is the ONLY place locator bytes (DATA) become a path.
// Each refusal has its own cause; the accepted cases resolve INSIDE the root file's directory; `..` is refused in every kind (not only an escaping one); a
// symbolic link anywhere on a kind-1 path is refused; a kind-1 target must be a regular file; kinds 2 and 3 need the policy. Real files in a private temp directory.
#include "native_locator_resolver.hpp"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
namespace db = scratchbird::storage::database;
namespace fs = std::filesystem;
using E = db::LocatorResolveError;
int failures = 0;
void Check(bool ok, const std::string& what) {
  if (!ok) { std::printf("FAIL %s\n", what.c_str()); ++failures; }
}
std::vector<unsigned char> B(const std::string& s) { return {s.begin(), s.end()}; }
db::LocatorResolution R(const fs::path& root, std::uint16_t kind, const std::string& text, db::LocatorPolicy policy = {}) {
  const auto bytes = B(text);
  return db::ResolveLocator(root.string(), kind, bytes, policy);
}
}  // namespace

int main() {
  fs::path base = fs::temp_directory_path() / ("sbct-fs-locator-" + std::to_string(::getpid()));  // honours TMPDIR (the ctest policy exports a disk directory)
  fs::remove_all(base);
  fs::create_directories(base / "sub" / "deeper");
  fs::create_directories(base / "elsewhere");
  const fs::path root = base / "root.sbd";
  std::ofstream(root) << "root";
  std::ofstream(base / "member.sbm") << "m";
  std::ofstream(base / "sub" / "deeper" / "inner.sbm") << "i";
  std::ofstream(base / "elsewhere" / "outside.sbm") << "o";
  std::error_code ec;
  fs::create_symlink("member.sbm", base / "link.sbm", ec);
  fs::create_symlink(base / "elsewhere", base / "dirlink", ec);
  fs::create_symlink("elsewhere/outside.sbm", base / "sub" / "escape.sbm", ec);

  // accepted
  { const auto r = R(root, 1, "member.sbm"); Check(r.ok() && fs::path(r.path).filename() == "member.sbm" && fs::equivalent(r.path, base / "member.sbm"), "kind 1 resolves against the ROOT file's directory"); Check(r.inode != 0, "inode reported"); }
  { const auto r = R(root, 1, "sub/deeper/inner.sbm"); Check(r.ok() && fs::equivalent(r.path, base / "sub" / "deeper" / "inner.sbm"), "kind 1 resolves in a sub directory"); }
  { const auto r = R(root, 1, "./sub//deeper/./inner.sbm"); Check(r.ok(), "separators and . are normalised"); }
  // refused, each its own cause
  Check(R(root, 1, "").error == E::empty, "empty bytes");
  Check(R(root, 1, "/").error == E::relative_is_absolute, "kind 1 beginning with a separator");
  Check(R(root, 1, "./").error == E::empty, "no component");
  Check(R(root, 1, std::string("a\0b", 3)).error == E::contains_nul, "NUL");
  Check(R(root, 1, std::string(4097, 'a')).error == E::too_long, "longer than 4096");
  Check(R(root, 0, "member.sbm").error == E::kind_unsupported, "kind 0");
  Check(R(root, 4, "member.sbm").error == E::kind_unsupported, "kind 4 (URI) is reserved");
  Check(R(root, 1, "../root.sbd").error == E::parent_component, "a leading ..");
  Check(R(root, 1, "sub/../member.sbm").error == E::parent_component, ".. even where it stays inside is refused");
  Check(R(root, 1, "sub/deeper/..").error == E::parent_component, "a trailing ..");
  Check(R(root, 1, "link.sbm").error == E::symlink_component, "a symbolic link as the target");
  Check(R(root, 1, "dirlink/outside.sbm").error == E::symlink_component, "a symbolic link as a directory component (escape)");
  Check(R(root, 1, "sub/escape.sbm").error == E::symlink_component, "a link out of a sub directory");
  Check(R(root, 1, "sub").error == E::not_regular_file, "a directory is not a member");
  Check(R(root, 1, "nothing.sbm").error == E::not_found, "missing target");
  Check(R(root, 1, "nodir/x.sbm").error == E::not_found, "missing directory");
  Check(R(root, 1, "member.sbm/x").error == E::not_found, "a file used as a directory");
  Check(R(base / "no" / "root.sbd", 1, "member.sbm").error == E::root_directory_unresolvable, "the root's directory cannot be resolved");
  // kinds 2 and 3 need the policy
  Check(R(root, 2, (base / "member.sbm").string()).error == E::absolute_denied, "absolute denied by the default policy");
  Check(R(root, 3, "/dev/null").error == E::device_denied, "block device denied by the default policy");
  db::LocatorPolicy allow;
  allow.allow_absolute = allow.allow_block_device = true;
  { const auto r = R(root, 2, (base / "member.sbm").string(), allow); Check(r.ok() && fs::equivalent(r.path, base / "member.sbm"), "absolute admitted when the policy allows it"); }
  Check(R(root, 2, "member.sbm", allow).error == E::absolute_is_relative, "kind 2 must begin with a separator");
  Check(R(root, 2, (base / "sub" / ".." / "member.sbm").string(), allow).error == E::parent_component, ".. refused in an absolute locator as well");
  Check(R(root, 2, (base / "sub").string(), allow).error == E::not_regular_file, "an absolute directory is not a member");
  Check(R(root, 3, "/dev/null", allow).error == E::not_block_device, "kind 3 target must be a block device (/dev/null is a character device)");
  Check(R(root, 2, (base / "gone").string(), allow).error == E::not_found, "absolute and missing");
  // distinct names
  Check(std::string(db::LocatorResolveErrorName(E::symlink_component)) == "symlink_component" && std::string(db::LocatorResolveErrorName(E::parent_component)) == "parent_component", "cause names");
  fs::remove_all(base);
  std::printf(failures == 0 ? "fs_locator_resolver PASS\n" : "fs_locator_resolver FAIL (%d)\n", failures);
  return failures == 0 ? 0 : 1;
}
