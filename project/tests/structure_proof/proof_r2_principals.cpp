// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R2_PRINCIPALS (audit P4; durable-writers design 4; tests.md P1-P3; replaces U.4 of proof_r2_growth_agents_unbuilt, except the worker
// principal, which stays RED).
//
// P1 principals_in_created_file: what a production-created file REALLY holds, measured from its committed security rows (read-only, the production visibility reader and
// the typed security codec: shared-code limit stated) and compared with what the policy pack declares (counts derived from the pack's own files, never hard-coded):
// one principal per pack agent type, their grants and role memberships, the agent_principal_binding rows; then the SERVING open's facts (the principals found by UUID for
// L5, FCMA and PAMA and their rights as the engine's authorization projection computed them) against an INDEPENDENT closure over the raw rows (direct grants, memberships,
// role grants, denies) written here.
// P3 evidence_rights: the frame's own refusals for a principal that lacks a right (the production facts with one adjustment through the test seam): no evidence-append
// right -> AGENT.EVIDENCE.APPEND_DENIED and nothing written; no lifecycle control, no control-internal, or approve alone -> AGENT.AUTHORIZATION_DENIED with refusal
// evidence (growth_refused) in a committed transaction; a principal not found by UUID -> AGENT.PRINCIPAL_NOT_PROVISIONED and nothing written; the growth never runs.
// P2 (agent type sessions) is asserted inside proof_r2_growth_evidence (E1/E2: the session LEDGER record's principal equals the entries' principal; FCMA's own refusal
// carries FCMA's principal and its agent-type constant; no agent session uses L5's principal).
// The proof ends with the single-file assertion.

#include "catalog_security_constants.hpp"
#include "growth_proof_main.hpp"
#include "native_audit_oracle.hpp"
#include "native_growth_test_support.hpp"

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace au = scratchbird::tests::audit;
namespace d = scratchbird::storage::disk;
namespace cat = scratchbird::core::catalog;
namespace fs = std::filesystem;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using Id = std::array<unsigned char, 16>;

struct ChildRun {
  int status = -1;
  std::vector<std::string> lines;
};
ChildRun RunChild(const std::string& command) {
  ChildRun run;
  FILE* pipe = ::popen((command + " 2>&1").c_str(), "r");
  if (!pipe) return run;
  char buffer[4096];
  std::string pending;
  while (std::fgets(buffer, sizeof buffer, pipe)) {
    pending += buffer;
    std::size_t nl;
    while ((nl = pending.find('\n')) != std::string::npos) {
      run.lines.push_back(pending.substr(0, nl));
      pending.erase(0, nl + 1);
    }
  }
  if (!pending.empty()) run.lines.push_back(pending);
  const int rc = ::pclose(pipe);
  run.status = WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
  return run;
}
std::string Field(const std::string& line, const std::string& key) {
  const auto at = line.find(" " + key + "=");
  if (at == std::string::npos) return {};
  const auto start = at + key.size() + 2;
  const auto end = line.find(' ', start);
  return line.substr(start, end == std::string::npos ? std::string::npos : end - start);
}
std::string FindLine(const ChildRun& run, const std::string& tag) {
  for (const auto& line : run.lines)
    if (line.rfind("PROOF " + tag + " ", 0) == 0) return line;
  return {};
}
u64 Num(const std::string& s) { return std::strtoull(s.c_str(), nullptr, 10); }
std::string HexOf(const Id& id) { return au::Hex(id.data(), 16); }
const std::string kNilHex(32, '0');

std::string ReadFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
// The pack's own declaration of agent types and rights (crude text scan of agent_authority.json: the counts the created file must match).
struct PackCounts {
  u64 agent_types = 0, agent_authority_rights = 0;
};
PackCounts CountPack(const std::string& text) {
  PackCounts c;
  const auto types_at = text.find("\"agent_types\"");
  const auto auth_at = text.find("\"agent_authority\"");
  if (types_at == std::string::npos || auth_at == std::string::npos || auth_at > types_at) return c;
  const auto quoted_after = [&](std::size_t from) {  // the next quoted string after `from`'s colon
    const auto open = text.find('"', text.find(':', from));
    const auto close = text.find('"', open + 1);
    return text.substr(open + 1, close - open - 1);
  };
  std::set<std::string> types;
  for (auto at = text.find("\"agent_type_id\"", types_at); at != std::string::npos; at = text.find("\"agent_type_id\"", at + 1)) {
    types.insert(quoted_after(at));
    ++c.agent_types;
  }
  // A cluster-only authority entry (its type is not in agent_types) is not provisioned by a standalone create: its rights are not counted (measured, not assumed).
  for (auto at = text.find("\"agent_type_id\"", auth_at); at != std::string::npos && at < types_at; at = text.find("\"agent_type_id\"", at + 1)) {
    const auto id = quoted_after(at);
    const auto rights_at = text.find("\"rights\"", at);
    const auto open = text.find('[', rights_at), close = text.find(']', open);
    u64 n = 0;
    for (auto q = text.find('"', open); q != std::string::npos && q < close; q = text.find('"', q + 1)) {
      q = text.find('"', q + 1);
      ++n;
    }
    if (types.count(id)) c.agent_authority_rights += n;
  }
  return c;
}

// The independent closure: the rights a principal holds = direct allow grants + the grants of every role/group it is (transitively) a member of, minus anything denied.
std::set<unsigned> RightsOf(const st::ProofSecurityRows& rows, const Id& principal) {
  std::set<Id> subjects{principal};
  for (bool grew = true; grew;) {
    grew = false;
    for (const auto& g : rows.grants)
      if (g.grant_class == 2 || g.grant_class == 3)
        if (subjects.count(g.member) && !subjects.count(g.parent)) {
          subjects.insert(g.parent);
          grew = true;
        }
  }
  std::set<unsigned> allowed, denied;
  for (const auto& g : rows.grants)
    if (g.grant_class == 1 && subjects.count(g.subject)) (g.deny ? denied : allowed).insert(g.right);
  for (auto r : denied) allowed.erase(r);
  return allowed;
}
}  // namespace

int main(int argc, char** argv) {
  if (const int child = au::OracleChildMain(argc, argv); child >= 0) return child;
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072} --serving-bin PATH --child-bin PATH\n");
    return 2;
  }
  std::string child_bin;
  for (int i = 1; i + 1 < argc; ++i)
    if (std::string(argv[i]) == "--child-bin") child_bin = argv[i + 1];
  const std::string self = argv[0][0] == '/' ? std::string(argv[0]) : (fs::current_path() / argv[0]).string();
  std::printf("PROOF r2_principals page_size=%u%s\n", S, S == 4096 ? " (tentative size)" : "");
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r2_principals");
  const u64 T0 = 2 * gr::MemberTotal(S) + gr::NativeResourceContentPages(S);  // OLD 2 * SmallTotal(S) (2026-12-15: twice the old room plus ONE pack extent)
  const auto created = fixture.Create(T0);
  if (!created.ok) {
    std::printf("A.1 FAIL create refused: %s %s\n", created.code.c_str(), created.detail.c_str());
    return rep.Finish("r2_principals", S, fixture) | 1;
  }
  st::ProofFinding head;
  head.Require(!child_bin.empty() && fs::exists(child_bin), "A.1 --child-bin names the serving child");
  rep.Report("A.1 inputs", head);
  if (!head.ok) return rep.Finish("r2_principals", S, fixture) | 1;

  // ================================================================ P1
  {
    st::ProofFinding f;
    const auto rows = fixture.ReadSecurityRows();
    f.Require(rows.ok, "P1: the security rows of the created file read: " + rows.error);
    const auto pack = CountPack(ReadFile(fs::path(SB_DEFAULT_POLICY_PACK_ROOT) / "policies" / "agent_authority.json"));
    f.Require(pack.agent_types > 0 && pack.agent_authority_rights > 0, "P1: the pack's own files declare agent types and rights (" + std::to_string(pack.agent_types) + " types, " + std::to_string(pack.agent_authority_rights) + " rights)");
    u64 service_principals = 0, l5 = 0, bootstrap = 0, privilege = 0, memberships = 0, bindings = 0, group_memberships = 0;
    std::set<Id> agent_principals;
    for (const auto& p : rows.principals) {
      if (p.bootstrap) ++bootstrap;
      else if (p.service && p.authority_class == 2) ++l5;
      else if (p.service) {
        ++service_principals;
        agent_principals.insert(p.id);
      }
    }
    u64 agent_grants = 0, agent_memberships = 0;
    for (const auto& g : rows.grants) {
      if (g.grant_class == 1) {
        ++privilege;
        if (agent_principals.count(g.subject)) ++agent_grants;
      } else if (g.grant_class == 2) {
        ++memberships;
        if (agent_principals.count(g.member)) ++agent_memberships;
      } else if (g.grant_class == 3) {
        ++group_memberships;
      } else if (g.grant_class == 4) {
        ++bindings;
      }
    }
    f.Note("MEASURED in the created file: rows=" + std::to_string(rows.rows) + " principals=" + std::to_string(rows.principals.size()) + " (bootstrap " + std::to_string(bootstrap) + ", L5 " +
           std::to_string(l5) + ", agent " + std::to_string(service_principals) + ") roles=" + std::to_string(rows.roles.size()) + " groups=" + std::to_string(rows.groups) +
           " privilege grants=" + std::to_string(privilege) + " (to agent principals " + std::to_string(agent_grants) + ") role memberships=" + std::to_string(memberships) +
           " (of agent principals " + std::to_string(agent_memberships) + ") group memberships=" + std::to_string(group_memberships) + " agent_principal_binding rows=" + std::to_string(bindings));
    f.Require(service_principals == pack.agent_types, "P1: exactly one principal per pack agent type: " + std::to_string(service_principals) + " vs " + std::to_string(pack.agent_types));
    f.Require(l5 == 1 && bootstrap == 1, "P1: one L5 service principal and one bootstrap principal besides the agents");
    f.Require(agent_grants == pack.agent_authority_rights, "P1: the agents' direct grants equal the pack's declared rights: " + std::to_string(agent_grants) + " vs " + std::to_string(pack.agent_authority_rights));
    f.Require(agent_memberships == pack.agent_types, "P1: every agent type principal has exactly one role membership: " + std::to_string(agent_memberships));
    f.Require(bindings > 0 && bindings <= pack.agent_types, "P1: agent_principal_binding rows exist for the types that have a policy (" + std::to_string(bindings) + "); the principal-only types (workers, readers) have none");
    // the serving open's facts against the independent closure
    st::ProofFinding g;
    const fs::path copy = fixture.CopyDatabaseTo("scenario_principals.sbdb");
    const auto run = RunChild("'" + child_bin + "' ev_principals '" + copy.string() + "'");
    g.Require(run.status == 0, "P1: the serving child ran: status " + std::to_string(run.status));
    std::set<std::string> seen;
    // NEW (P4a): + the L4 growth worker (its own principal and binding row, SB_AGENT_WORKER_TYPE_BINDING). OLD: L5, FCMA, PAMA.
    for (const char* tag : {"agents_l5", "agents_fcma", "agents_pama", "agents_growth_worker"}) {
      const auto line = FindLine(run, tag);
      const std::string principal = Field(line, "principal");
      g.Require(!line.empty() && principal.size() == 32 && principal != kNilHex, std::string("P1: the open found a principal for ") + tag + " by UUID");
      seen.insert(principal);
      Id id{};
      for (std::size_t i = 0; i < 16 && 2 * i + 1 < principal.size(); ++i) id[i] = static_cast<unsigned char>(std::stoi(principal.substr(2 * i, 2), nullptr, 16));
      const bool is_l5 = std::string(tag) == "agents_l5";
      bool known = false;
      for (const auto& p : rows.principals) known = known || (p.id == id && p.service && !p.bootstrap);
      g.Require(known, std::string("P1: ") + tag + "'s principal is a committed service principal in the file's own rows");
      if (!is_l5) {
        u64 own_bindings = 0;
        for (const auto& b : rows.grants)
          if (b.grant_class == 4 && b.subject == id) ++own_bindings;
        g.Require(own_bindings == 1, std::string("P1: ") + tag + " has exactly one agent_principal_binding row");
        u64 own_memberships = 0;
        for (const auto& m : rows.grants)
          if (m.grant_class == 2 && m.member == id) ++own_memberships;
        g.Require(own_memberships == 1, std::string("P1: ") + tag + " has exactly one role membership (its task-group role)");
        const auto rights = RightsOf(rows, id);
        const auto has = [&](cat::CatalogSecurityRight r) { return rights.count(static_cast<unsigned>(r)) != 0; };
        g.Require((Field(line, "append") == "1") == has(cat::CatalogSecurityRight::OBS_AGENT_EVIDENCE_APPEND) &&
                      (Field(line, "lifecycle") == "1") == has(cat::CatalogSecurityRight::FILESPACE_LIFECYCLE_CONTROL) &&
                      (Field(line, "internal") == "1") == has(cat::CatalogSecurityRight::OBS_AGENT_CONTROL_INTERNAL) &&
                      (Field(line, "approve") == "1") == has(cat::CatalogSecurityRight::OBS_AGENT_ACTION_APPROVE),
                  std::string("P1: the engine's projection of ") + tag + "'s rights (append " + Field(line, "append") + ", lifecycle " + Field(line, "lifecycle") + ", internal " + Field(line, "internal") +
                      ", approve " + Field(line, "approve") + ") equals the independent closure over the raw rows");
      }
      g.Note(std::string("RIGHTS FACT ") + tag + ": " + line.substr(line.find("append=") == std::string::npos ? 0 : line.find("append=")));
    }
    g.Require(seen.size() == 4, "P1: L5, FCMA, PAMA and the growth worker hold four different principals");  // OLD: 3 (no worker principal)
    {
      // OLD: the L4 growth worker was one of the principal-only types (no binding row). NEW (P4a, SB_AGENT_WORKER_TYPE_BINDING): it has constant 33 and ONE binding
      // row targeting that constant; the other principal-only types still have none (proof_r2_growth_agents_unbuilt U.4, narrowed).
      const u64 principal_only = pack.agent_types - bindings;
      g.Note("worker/reader types without a binding row: " + std::to_string(principal_only));
    }
    rep.Report("P1 principals_in_created_file: measured rows vs the pack, and the engine's rights vs an independent closure", f);
    rep.Report("P1 serving facts", g);
    std::error_code ec;
    fs::remove(copy, ec);
  }

  // ================================================================ P3
  {
    st::ProofFinding f;
    const fs::path copy = fixture.CopyDatabaseTo("scenario_rights.sbdb");
    const auto run = RunChild("'" + child_bin + "' ev_rights '" + copy.string() + "'");
    std::string result_line;
    for (const auto& line : run.lines) {
      if (line.rfind("CHECK_FAIL ", 0) == 0) f.Require(false, "ev_rights: " + line.substr(11));
      if (line.rfind("CHILD_RESULT", 0) == 0) result_line = line;
      if (line.rfind("REFUSED", 0) == 0) f.Require(false, "ev_rights: the serving open was refused: " + line);
    }
    f.Require(!result_line.empty() && result_line.find("failures=0") != std::string::npos && run.status == 0, "P3: the child finished clean: " + result_line);
    const auto oracle = au::RunOracleInNewProcess(self, copy, S);
    f.Require(oracle.ran && oracle.error.empty(), "P3: the independent oracle (new process) accepts the chain: " + oracle.error);
    // variants 2, 3, 4 each wrote {growth_refused, seal}; 1 and 5 wrote nothing: ordinals 1..6
    f.Require(oracle.entries == 7, "P3: exactly three refusals were written (variants 2, 3, 4), two entries each, and nothing for variants 1 and 5: " + std::to_string(oracle.entries) + " entries");
    for (u64 variant = 0; variant < 3; ++variant) {
      const u64 refused_ordinal = 1 + 2 * variant;
      const au::OracleRun::Entry* refused = nullptr;
      const au::OracleRun::Entry* seal = nullptr;
      for (const auto& e : oracle.entry_list) {
        if (e.ordinal == refused_ordinal) refused = &e;
        if (e.ordinal == refused_ordinal + 1) seal = &e;
      }
      const std::string name = "variant " + std::to_string(variant + 2);
      f.Require(refused && seal && refused->kind == 19 && seal->kind == 2 && refused->txn == seal->txn && refused->outcome == 2 && ((refused->payload[0] >> 40) & 0xffff) == 4,
                "P3 " + name + ": growth_refused (outcome refused, agent code authorization_denied) + its seal, one transaction");
      if (refused) {
        const auto t = oracle.txns.find(refused->order);
        f.Require(t != oracle.txns.end() && t->second.state == "committed" && t->second.uuid == refused->txn, "P3 " + name + ": the refusal's transaction is committed (the refusal is durable evidence)");
      }
    }
    f.Require(fixture.Open().ok, "P3: the file still opens");
    std::error_code ec;
    fs::remove(copy, ec);
    rep.Report("P3 evidence_rights: refusals without the right, with evidence where evidence may be written", f);
  }
  return rep.Finish("r2_principals", S, fixture);
}
