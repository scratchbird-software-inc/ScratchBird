// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_FS_RECONCILE_ORACLE (filespace catalog P2; tests.md C5 and C6; plain, size-independent).
// The reconcile table (design 2.5, owner Q2 state authority) as DATA written independently of the engine function: for the whole cross product
//   catalog state (absent + 15) x directory state (absent + 15) x member file (absent, verifies, identity wrong, short) = 16 x 16 x 4 = 1024 triples
// the engine's ClassifyFilespace must agree with this table on EVERY triple; the transition table (225 ordered pairs) likewise; each class has exactly one
// resume action; the admission of a directory state (read-write, read-only, fenced, not opened) is the design's 4.2 table.
// Recorded limit: the table in this file and the engine's function are two encodings of ONE design text; they agree with each other, not with a third source.
#include "native_filespace_reconcile.hpp"

#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <utility>

namespace {
namespace api = scratchbird::engine::internal_api;
using api::FilespaceMemberStatus;
using api::FilespaceReconcileClass;
int failures = 0, checks = 0;
std::string first_failure;
void Check(bool ok, const std::string& what) {
  ++checks;
  if (!ok) {
    ++failures;
    if (first_failure.empty()) first_failure = what;
    if (failures < 20) std::printf("FAIL %s\n", what.c_str());
  }
}
constexpr int kAbsent = 0;
// State codes: 1 online, 2 read_only, 3 detached, 4 archived, 5 dropped, 6 creating, 7 initializing, 8 maintenance, 9 moving, 10 relocating_objects,
// 11 promoting, 12 demoting, 13 detaching, 14 drop_pending, 15 quarantine.
// The legal single steps, written as (from, to) pairs exactly as design 3.4 lists them (any -> quarantine expanded).
const std::set<std::pair<int, int>>& Legal() {
  static const std::set<std::pair<int, int>> legal = [] {
    std::set<std::pair<int, int>> s = {{6, 7}, {7, 1}, {7, 2}, {1, 2}, {2, 1}, {1, 8}, {8, 1}, {1, 13}, {13, 3}, {3, 1}, {1, 9}, {9, 1},
                                       {1, 14}, {2, 14}, {3, 14}, {14, 5}, {15, 1}, {15, 2}, {15, 3}};
    for (int from = 1; from <= 14; ++from) s.insert({from, 15});
    return s;
  }();
  return legal;
}
std::string Expect(int catalog, int directory, int member) {
  const bool has_c = catalog != kAbsent, has_d = directory != kAbsent;
  const bool ok = member == 1;
  const auto needs = [&](const char* cls) { return std::string(ok ? cls : "member_unverified"); };
  if (!has_c && !has_d) return "nothing";
  if (!has_c || catalog == 5) return has_d ? "orphan_member" : "dropped";
  if (catalog == 14) return !has_d ? "drop_slot_removed" : directory == 14 ? "drop_directory_marked" : "drop_started";
  if (catalog == 6) {
    if (!has_d) return member == 2 ? "ambiguous" : "add_started";
    return directory == 7 ? needs("add_formatted") : "ambiguous";
  }
  if (!has_d) return catalog == 1 ? needs("directory_behind") : "ambiguous";
  if (directory == catalog) return catalog == 7 ? "ambiguous" : needs("consistent");
  if (catalog == 1 && directory == 7) return needs("add_catalog_ahead");
  if (Legal().count({directory, catalog})) return needs("state_catalog_ahead");
  return "ambiguous";
}
FilespaceMemberStatus Member(int m) {
  switch (m) {
    case 0: return FilespaceMemberStatus::absent;
    case 1: return FilespaceMemberStatus::verifies;
    case 2: return FilespaceMemberStatus::identity_wrong;
    default: return FilespaceMemberStatus::short_file;
  }
}
std::optional<unsigned> Opt(int v) { return v == kAbsent ? std::nullopt : std::optional<unsigned>(static_cast<unsigned>(v)); }
}  // namespace

int main() {
  std::map<std::string, unsigned> by_class;
  unsigned triples = 0;
  for (int c = 0; c <= 15; ++c)
    for (int d = 0; d <= 15; ++d)
      for (int m = 0; m < 4; ++m) {
        const auto got = api::FilespaceReconcileClassName(api::ClassifyFilespace(Opt(c), Opt(d), Member(m)));
        const auto want = Expect(c, d, m);
        ++triples;
        ++by_class[want];
        Check(want == got, "C5.a (catalog " + std::to_string(c) + ", directory " + std::to_string(d) + ", member " + std::to_string(m) + "): table " + want + ", engine " + got);
      }
  Check(triples == 1024, "C5.a the cross product has 1024 triples");
  // C5.b every class that is reachable appears, and the ones that must not appear never do
  for (const char* cls : {"nothing", "consistent", "add_started", "add_formatted", "add_catalog_ahead", "state_catalog_ahead", "drop_started", "drop_directory_marked",
                          "drop_slot_removed", "dropped", "orphan_member", "directory_behind", "member_unverified", "ambiguous"})
    Check(by_class[cls] > 0, std::string("C5.b class ") + cls + " is reached by the table");
  // C5.b names are pairwise distinct (one distinct code per class)
  {
    std::set<std::string> names;
    for (unsigned i = 0; i <= static_cast<unsigned>(FilespaceReconcileClass::ambiguous); ++i)
      names.insert(api::FilespaceReconcileClassName(static_cast<FilespaceReconcileClass>(i)));
    Check(names.size() == static_cast<unsigned>(FilespaceReconcileClass::ambiguous) + 1, "C5.b 14 classes, 14 names");
  }
  // C5.c the root: only CONSISTENT serves; (online, online, verifies) is consistent, an interrupted add is not
  Check(api::ClassifyFilespace(1, 1, FilespaceMemberStatus::verifies) == FilespaceReconcileClass::consistent, "C5.c (online, online, verifies) is the one serving class of the root");
  Check(api::ClassifyFilespace(1, 7, FilespaceMemberStatus::verifies) != FilespaceReconcileClass::consistent, "C5.c an initializing slot with an online row is not consistent");
  // C6 the transition table: 225 ordered pairs
  unsigned legal = 0;
  for (int from = 1; from <= 15; ++from)
    for (int to = 1; to <= 15; ++to) {
      const bool want = Legal().count({from, to}) != 0;
      legal += want;
      Check(api::FilespaceTransitionAllowed(from, to) == want, "C6 transition " + std::to_string(from) + " -> " + std::to_string(to) + (want ? " is legal" : " is illegal"));
    }
  Check(legal == Legal().size(), "C6 every listed pair lies inside 1..15");
  Check(!api::FilespaceTransitionAllowed(0, 1) && !api::FilespaceTransitionAllowed(1, 16) && !api::FilespaceTransitionAllowed(1, 1), "C6 unregistered codes and self transitions are illegal");
  // design 4.2 admission
  Check(api::AdmissionForDirectoryState(1) == api::FilespaceAdmission::read_write && api::AdmissionForDirectoryState(2) == api::FilespaceAdmission::read_only, "C5 admission: online read-write, read_only read-only");
  for (unsigned s : {8u, 9u, 10u, 11u, 12u, 13u}) Check(api::AdmissionForDirectoryState(s) == api::FilespaceAdmission::fenced_read_only, "C5 admission: state " + std::to_string(s) + " is fenced read-only");
  for (unsigned s : {3u, 4u, 5u, 6u, 7u, 14u, 15u}) Check(api::AdmissionForDirectoryState(s) == api::FilespaceAdmission::not_opened, "C5 admission: state " + std::to_string(s) + " is not opened");
  std::printf("%s fs_reconcile_oracle checks=%d failures=%d triples=%u legal_transitions=%u\n", failures == 0 ? "PASS" : "FAIL", checks, failures, triples, legal);
  if (failures) std::printf("FIRST_FAILING_LINE %s\n", first_failure.c_str());
  return failures == 0 ? 0 : 1;
}
