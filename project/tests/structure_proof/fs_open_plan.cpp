// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
// SEARCH_KEY: SB_FS_OPEN_PLAN_TEST (filespace catalog P3; tests.md C5 extended). The per-member OUTCOME of an open (native_filespace_open_plan.hpp), checked against
// an independent table written here from the owner's rules (Q23-Q25), for every (catalog state, directory state) pair, as root and as non-root, supplied and not,
// in discovery and in final mode; shadows; acknowledgement; the locator rule. The classification itself is fs_reconcile_oracle's business.
#include "native_filespace_open_plan.hpp"
#include <cstdio>
#include <string>

namespace {
namespace api = scratchbird::engine::internal_api;
namespace pg = scratchbird::storage::page;
using scratchbird::core::platform::Uuid;
using D = api::FilespaceDisposition;
int failures = 0;
void Check(bool ok, const std::string& what) { if (!ok) { std::printf("FAIL %s\n", what.c_str()); ++failures; } }
Uuid Id(unsigned n) { Uuid u; u.bytes[0] = 0x01; u.bytes[6] = 0x70; u.bytes[8] = 0x80; u.bytes[15] = static_cast<unsigned char>(n); u.bytes[14] = 0x55; return u; }
pg::NativeFilespaceDirectoryRecord Slot(const Uuid& id, unsigned role, unsigned state, const Uuid& locator = {}, const Uuid& shadow_of = {}) {
  pg::NativeFilespaceDirectoryRecord r;
  r.bootstrap.filespace_uuid = id; r.bootstrap.filespace_role = static_cast<std::uint16_t>(role); r.bootstrap.lifecycle_state = static_cast<std::uint16_t>(state);
  r.bootstrap.page_size_bytes = 8192; r.total_pages = 100; r.locator_uuid = locator; r.shadow_of_uuid = shadow_of;
  return r;
}
// The independent expectation for a NON-root, non-shadow member with catalog state C (0 = absent) and directory state D (0 = absent), supplied or not.
// Written from the owner's rules, not from the classifier: refuse = {state_catalog_ahead, directory_behind, ambiguous}; the rest continue.
enum class X { admit, needs_open, not_opened, orphan, refused, none };
X Expect(unsigned c, unsigned d, bool supplied, bool discovery) {
  const auto serving = [](unsigned s) { return s == 1 || s == 2 || (s >= 8 && s <= 13); };
  if (!c && !d) return X::none;
  if (!c || c == 5) return d ? X::orphan : (c == 5 ? X::not_opened : X::none);  // absent / dropped catalog: a slot is an orphan, no slot is a tombstone (dropped: kept, not opened)
  if (c == 14) return X::not_opened;                              // drop_pending: any slot state or none
  if (c == 6) return d == 0 || d == 7 ? X::not_opened : X::refused;  // creating: no slot (add_started) or initializing (add_formatted); else ambiguous
  if (!d) return c == 1 ? X::refused : X::refused;                // online / other without a slot: directory_behind or ambiguous
  if (c == d) { if (d == 7) return X::refused; return serving(d) ? (supplied ? X::admit : discovery ? X::needs_open : X::refused) : X::not_opened; }
  if (c == 1 && d == 7) return X::not_opened;                     // add_catalog_ahead
  return X::refused;                                              // a legal single step (state_catalog_ahead) or ambiguous: both refuse
}
}  // namespace

int main() {
  const Uuid root = Id(1), member = Id(2), locator = Id(3);
  for (unsigned c = 0; c <= 15; ++c)
    for (unsigned d = 0; d <= 15; ++d)
      for (int supplied = 0; supplied < 2; ++supplied)
        for (int discovery = 0; discovery < 2; ++discovery) {
          if (!c && !d) continue;
          std::vector<pg::NativeFilespaceDirectoryRecord> dir{Slot(root, 1, 1)};
          std::vector<api::FilespaceManifestFact> manifests{{root, 1, {}}};
          if (d) dir.push_back(Slot(member, 5, d, locator));
          if (c) manifests.push_back({member, c, locator});
          std::vector<api::FilespaceLocatorFact> locators{{locator, member, 1, {'m'}}};
          std::vector<Uuid> sup{root};
          if (supplied) sup.push_back(member);
          api::FilespacePlanInput in;
          in.directory = dir; in.manifests = manifests; in.locators = locators; in.root = root; in.supplied = sup; in.discovery = discovery != 0;
          const auto plan = api::PlanFilespaceMembers(in);
          const std::string at = " C=" + std::to_string(c) + " D=" + std::to_string(d) + " supplied=" + std::to_string(supplied) + " discovery=" + std::to_string(discovery);
          Check(plan.built, "the plan builds" + at);
          const api::FilespaceMemberOutcome* m = nullptr;
          for (const auto& o : plan.members) if (o.filespace_uuid == member) m = &o;
          const auto want = Expect(c, d, supplied != 0, discovery != 0);
          if (want == X::none) { Check(m == nullptr, "no entry for (absent, absent)" + at); continue; }
          if (!m) { Check(false, "an entry exists" + at); continue; }
          const auto got = m->disposition == D::admit ? X::admit : m->disposition == D::needs_open ? X::needs_open : m->disposition == D::orphan ? X::orphan
                         : m->disposition == D::refused ? X::refused : X::not_opened;
          Check(got == want, "disposition" + at + ": got " + api::FilespaceDispositionName(m->disposition));
          // the root is consistent and serves in every one of these cases
          Check(plan.members.front().is_root && plan.members.front().disposition == D::admit, "the root is admitted first" + at);
          Check((want == X::refused) == (plan.first_refusal != static_cast<std::size_t>(-1)), "first_refusal agrees" + at);
        }
  // the ROOT: only CONSISTENT serves; every other class refuses (the root's own slot/row states vary)
  for (unsigned c = 0; c <= 15; ++c)
    for (unsigned d = 0; d <= 15; ++d) {
      if (!c && !d) continue;
      std::vector<pg::NativeFilespaceDirectoryRecord> dir;
      std::vector<api::FilespaceManifestFact> manifests;
      if (d) dir.push_back(Slot(root, 1, d));
      if (c) manifests.push_back({root, c, {}});
      std::vector<Uuid> sup{root};
      api::FilespacePlanInput in; in.directory = dir; in.manifests = manifests; in.root = root; in.supplied = sup;
      const auto plan = api::PlanFilespaceMembers(in);
      // OLD: serves = c == 1 && d == 1 (only an online root opened; a read_only root was refused root_not_serving). NEW (SU-1, owner 2026-12-12
      // A-11 = a): a root that rests CONSISTENTLY in the durable read_only state (2, catalog and directory agreeing) also opens (its sessions are
      // simulated: the write gate never opens it). Every other root state still refuses, the fenced read-only states (8..13) included.
      const bool serves = (c == 1 && d == 1) || (c == 2 && d == 2);
      Check(plan.built && !plan.members.empty() && (plan.members.front().disposition == D::admit) == serves,
            "root C=" + std::to_string(c) + " D=" + std::to_string(d) + (serves ? " serves" : " refuses"));
      if (c == d && c >= 8 && c <= 13)
        Check(!plan.members.empty() && plan.members.front().refusal == api::FilespaceRefusalReason::root_not_serving,
              "root C=D=" + std::to_string(c) + " (fenced read-only) is still refused root_not_serving");
    }
  // shadows: never a refusal, never opened, degraded
  for (unsigned role : {2u, 15u}) {
    std::vector<pg::NativeFilespaceDirectoryRecord> dir{Slot(root, 1, 1), Slot(member, role, 1, locator, root)};
    std::vector<api::FilespaceManifestFact> manifests{{root, 1, {}}, {member, 1, locator}};
    std::vector<Uuid> sup{root};
    api::FilespacePlanInput in; in.directory = dir; in.manifests = manifests; in.root = root; in.supplied = sup;
    const auto plan = api::PlanFilespaceMembers(in);
    Check(plan.ok() && plan.degraded_shadow && plan.members.back().disposition == D::shadow_unavailable, "a shadow of role " + std::to_string(role) + " is unavailable and degrades, never refuses");
  }
  // acknowledgement
  {
    std::vector<pg::NativeFilespaceDirectoryRecord> dir{Slot(root, 1, 1), Slot(member, 5, 1, locator)};
    std::vector<api::FilespaceManifestFact> manifests{{root, 1, {}}, {member, 1, locator}};
    std::vector<api::FilespaceLocatorFact> locators{{locator, member, 1, {'m'}}};
    std::vector<Uuid> sup{root}, ack{member}, unknown{Id(9)}, root_ack{root};
    api::FilespacePlanInput in; in.directory = dir; in.manifests = manifests; in.locators = locators; in.root = root; in.supplied = sup;
    auto plan = api::PlanFilespaceMembers(in);
    Check(!plan.ok() && plan.members.back().disposition == D::refused, "an unsupplied serving member refuses");
    in.accepted_unavailable = ack;
    plan = api::PlanFilespaceMembers(in);
    Check(plan.ok() && plan.restricted_acknowledged && plan.members.back().disposition == D::acknowledged_unavailable, "acknowledged: offline, the open continues restricted");
    in.accepted_unavailable = unknown;
    plan = api::PlanFilespaceMembers(in);
    Check(!plan.ok() && plan.unknown_acknowledged.size() == 1, "an acknowledged UUID that is no member is refused");
    in.accepted_unavailable = root_ack;
    plan = api::PlanFilespaceMembers(in);
    Check(!plan.ok() && plan.root_acknowledged, "the root can never be acknowledged");
    // the locator rule: a member to open names a locator row
    in.accepted_unavailable = {};
    std::vector<api::FilespaceLocatorFact> none;
    in.locators = none; in.discovery = true;
    plan = api::PlanFilespaceMembers(in);
    Check(!plan.ok() && plan.members.back().refusal == api::FilespaceRefusalReason::locator_row_absent, "a member to open with no locator row refuses (locator_row_absent)");
    in.locators = locators;
    plan = api::PlanFilespaceMembers(in);
    Check(plan.ok() && plan.NeedsOpen() == 1 && plan.members.back().locator_kind == 1 && plan.members.back().locator_bytes.size() == 1, "discovery: needs_open carries the locator kind and bytes (DATA)");
  }
  std::printf(failures == 0 ? "fs_open_plan PASS\n" : "fs_open_plan FAIL (%d)\n", failures);
  return failures == 0 ? 0 : 1;
}
