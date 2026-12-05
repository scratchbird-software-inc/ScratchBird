// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R9_AUDIT_WRITER_REOPEN (durable writers P2, tests.md A3; owner 2026-12-04).
//
// The audit chain written and read back, at one page size S, on a PRODUCTION-created file:
//   A3.1 the fresh file (new-process oracle): exactly one entry, ordinal 0, kind genesis, one page
//   A3.2 the production Load derives the same head; N = 3*S + 2 audited entries (1 entry, 1 entry, 1 entry, then a commit seal, per transaction)
//        are appended through BOTH writer variants (the management-port variant on an agent thread, the owner-sink variant on this thread) across at
//        least three page boundaries, with the spare page prepared off the path for some boundaries and allocated inline for others
//   A3.3 after close, the NEW-PROCESS oracle: ordinals contiguous, every hash link, every page root cited by the next page, every link, the page count
//        ceil(entries / S), seals carry their counts, and the engine's head equals the oracle's
//   A3.4 a production Load of the reopened file derives the same head; an append after reopen continues the chain
//   Z.1  only the database file exists
#include "native_audit_rig.hpp"
#include "growth_proof_main.hpp"

#include <thread>

namespace {
namespace st = scratchbird::tests;
namespace au = scratchbird::tests::audit;
namespace gr = scratchbird::tests::growth;
namespace pg = scratchbird::storage::page;
namespace d = scratchbird::storage::disk;
}  // namespace

int main(int argc, char** argv) {
  if (const int child = au::OracleChildMain(argc, argv); child >= 0) return child;
  const std::uint32_t S = st::ProofPageSizeFromArguments(argc, argv);
  const std::string serving_bin = st::ProofServingBinFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r9_audit_writer_reopen page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r9_audit_writer_reopen");
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("create refused: %s %s\n", created.code.c_str(), created.detail.c_str());
    std::printf("PROOF_RED r9_audit_writer_reopen page_size=%u failures=1\nFIRST_FAILING_LINE create %s\n", S, created.code.c_str());
    return 1;
  }
  const std::string self = argv[0][0] == '/' ? std::string(argv[0]) : (std::filesystem::current_path() / argv[0]).string();
  const std::uint32_t slots = (S - 512) / 512;
  const std::uint64_t N = 3ull * slots + 2;
  std::uint64_t expected_entries = 1;
  pg::AuditChainHead engine_head;
  {  // A3.1
    st::ProofFinding f;
    const auto run = au::RunOracleInNewProcess(self, fixture.database_path(), S);
    f.Require(run.ran, "the oracle child ran");
    f.Require(run.error.empty(), "the oracle accepts the fresh chain: " + run.error);
    f.Require(run.entries == 1 && run.pages == 1 && run.entry_list.size() == 1 && run.entry_list[0].kind == 1 && run.entry_list[0].ordinal == 0,
              "one genesis entry on one page");
    rep.Report("A3.1 fresh file: one genesis entry (new-process oracle)", f);
  }
  {  // A3.2
    st::ProofFinding f;
    au::AuditRig rig(fixture.database_path());
    f.Require(rig.ok, "the rig opens and loads: " + rig.error);
    if (rig.ok) {
      auto head = rig.chain->head();
      f.Require(head.entries == 1 && head.pages == 1 && head.tail_used == 1, "Load derives the genesis head");
      std::uint64_t boundaries = 0, prepared = 0, inline_allocated = 0, written = 0;
      const auto note = [&](const pg::AuditAppendResult& r, const char* what) {
        f.Require(r.ok(), std::string(what) + " append refused " + std::string(pg::AuditChainCodeString(r.error)));
        if (r.ok()) {
          ++expected_entries;
          ++written;
          if (r.boundary_crossed) {
            ++boundaries;
            (r.spare_was_prepared ? prepared : inline_allocated)++;
          }
        }
      };
      // The agent variant: a thread with its own ManagementPort (own descriptor), the write scope = the chain's tail/spare + the allocation maps.
      pg::AuditManagementWriteScope scope(*rig.chain, rig.index);
      std::uint64_t txn_tag = 0;
      const auto run_txn = [&](d::CarefulWriteSink& sink, bool prepare_off_path, d::CarefulWriteSink* prepare_sink) {
        ++txn_tag;
        const auto txn = au::TestUuid(static_cast<unsigned>(txn_tag));
        std::uint64_t first = 0, last = 0;
        pg::AuditHash last_hash{};
        for (unsigned i = 0; i < 3; ++i) {
          const auto r = rig.chain->Append(sink, rig.Request(i % 2 ? 18 : 17, txn, 100 + txn_tag, static_cast<unsigned>(txn_tag)));
          note(r, "entry");
          if (!r.ok()) return;
          if (i == 0) first = r.ordinal;
          last = r.ordinal;
          last_hash = r.entry_hash;
          if (prepare_off_path && rig.chain->SpareNeeded()) (void)rig.chain->PrepareSpare(*prepare_sink);
        }
        auto seal = rig.Request(2, txn, 100 + txn_tag, static_cast<unsigned>(txn_tag));
        pg::PackAuditSealPayload(3, first, last, last_hash, seal.entry.payload);
        note(rig.chain->Append(sink, seal), "seal");
      };
      std::uint64_t done = 0;
      while (done < N + N / 3 && f.ok) {
        // alternate the writer: an agent thread through its management port, then this thread through the owner sink
        std::thread agent([&] {
          d::ManagementPort port;
          if (!port.Open(rig.file.device, rig.file.page_size(), rig.file.zero.total_pages).ok()) {
            f.Require(false, "management port opens");
            return;
          }
          port.AddWriteScope(&scope);
          run_txn(port, true, &port);
          run_txn(port, false, nullptr);
          f.Require(port.refused_range() == 0, "the management port refused no chain write (" + std::to_string(port.refused_range()) + ", last refused offset " + std::to_string(port.last_refused_offset()) + ", length " + std::to_string(port.last_refused_length()) + ", page " + std::to_string(port.last_refused_offset() / rig.file.page_size()) + ", tail " + std::to_string(rig.chain->head().tail_page) + ", spare " + std::to_string(rig.chain->has_spare()) + ")");
          (void)port.Close();
        });
        agent.join();
        run_txn(*rig.file.sink, true, rig.file.sink.get());
        done += 12;
      }
      f.Note("appended " + std::to_string(written) + " entries; boundaries=" + std::to_string(boundaries) + " prepared=" + std::to_string(prepared) + " inline=" + std::to_string(inline_allocated));
      f.Require(boundaries >= 3, "at least three page boundaries were crossed");
      f.Require(prepared >= 1 && inline_allocated >= 1, "boundaries used both a spare prepared off the path and an inline allocation");
      engine_head = rig.chain->head();
      f.Require(engine_head.entries == expected_entries, "the engine head counts every entry");
    }
    rig.Close();
    rep.Report("A3.2 append through both writer variants across page boundaries", f);
  }
  {  // A3.3
    st::ProofFinding f;
    const auto run = au::RunOracleInNewProcess(self, fixture.database_path(), S);
    f.Require(run.ran && run.error.empty(), "the new-process oracle accepts the chain: " + run.error);
    f.Require(run.entries == expected_entries && run.entries == engine_head.entries, "the oracle counts " + std::to_string(run.entries) + " entries, the writer " + std::to_string(expected_entries));
    f.Require(run.pages == (expected_entries + slots - 1) / slots && run.pages == engine_head.pages, "pages == ceil(entries / S): " + std::to_string(run.pages));
    f.Require(run.head_hex == au::Hex(engine_head.last_hash.data(), 32), "the engine's head hash equals the oracle's");
    std::uint64_t seals = 0;
    for (const auto& e : run.entry_list) {
      if (e.kind == 2) {
        ++seals;
        f.Require(e.p0 == 3 && e.p2 == e.p1 + 2, "a seal carries count 3 and a three-entry ordinal span");
      }
    }
    f.Require(seals > 0, "seals were written");
    for (std::size_t i = 0; i + 1 < run.page_list.size(); ++i)
      f.Require(run.page_list[i].used == slots && run.page_list[i].next == run.page_list[i + 1].number, "every page but the last is full and linked to the next");
    rep.Report("A3.3 new-process oracle: contiguous ordinals, links, page roots, head", f);
  }
  {  // A3.3b: the production serving open in a NEW process reports the chain it found
    st::ProofFinding f;
    if (serving_bin.empty()) {
      f.Require(false, "no --serving-bin / SB_PROOF_SERVING_BIN: the serving open (new process) could not be run");
    } else {
      const auto served = fixture.ServeInNewProcess(serving_bin);
      f.Require(served.first_line.rfind("SERVING state=serving ", 0) == 0, "the serving open serves: " + served.first_line);
      const auto at = served.all_output.find("AUDIT_CHAIN ");
      f.Require(at != std::string::npos, "the serving open reports the audit chain");
      if (at != std::string::npos) {
        const auto line = served.all_output.substr(at, served.all_output.find('\n', at) - at);
        f.Require(au::Field(line, "present") == "1" && au::Field(line, "code") == "none", "the chain is present and clean: " + line);
        f.Require(au::Field(line, "entries") == std::to_string(engine_head.entries), "the open's entry count equals the writer's: " + line);
        f.Require(au::Field(line, "pages") == std::to_string(engine_head.pages), "the open's page count equals the writer's: " + line);
        f.Require(au::Field(line, "head") == au::Hex(engine_head.last_hash.data(), 32), "the open's head hash equals the writer's head");
      }
    }
    rep.Report("A3.3b production serving open (new process): the chain is found, verified and its head equals the writer's", f);
  }
  {  // A3.4
    st::ProofFinding f;
    au::AuditRig rig(fixture.database_path());
    f.Require(rig.ok, "the rig reopens and loads: " + rig.error);
    if (rig.ok) {
      f.Require(rig.chain->head() == engine_head, "a production Load of the reopened file derives the writer's head");
      const auto r = rig.chain->Append(*rig.file.sink, rig.Request(23, au::TestUuid(900), 900, 9));
      f.Require(r.ok() && r.ordinal == engine_head.entries, "an append after reopen continues the chain");
      const auto verify = pg::VerifyAuditChain(*rig.file.sink, rig.binding, {});
      f.Require(verify.clean() && verify.walk.head.entries == engine_head.entries + 1, "the verifier reports a clean chain: " + std::string(pg::AuditChainCodeString(verify.first_error)) + " entries " + std::to_string(verify.walk.head.entries) + " page " + std::to_string(verify.walk.failing_page) + " ordinal " + std::to_string(verify.walk.failing_ordinal));
      f.Require(verify.limits.size() == 3, "the verifier reports its three limits");
    }
    rig.Close();
    rep.Report("A3.4 reopen: Load derives the head; the next append continues", f);
  }
  return rep.Finish("r9_audit_writer_reopen", S, fixture);
}
