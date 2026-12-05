// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R9_AUDIT_TAMPER (durable writers P2, tests.md A5; owner 2026-12-04).
//
// Tamper evidence at one page size S. A valid chain of at least four pages (genesis, audited transactions with commit seals) is built on a
// production-created file through the production writer; each case then mutates a COPY with raw byte writes and runs (a) the engine's verifier and
// (b) the independent oracle in a NEW process. The engine's first-failure code is asserted EXACTLY (one distinct code per cause); the oracle must
// flag the cases that corrupt the chain. Verification must not modify the file (digest before == after). Cases:
//   1a flipped payload byte, checksum not fixed          -> ENTRY_CHECKSUM_INVALID     1b same, checksum re-sealed -> PAYLOAD_DIGEST_MISMATCH
//   2  flipped transaction_uuid byte, re-sealed          -> ENTRY_HASH_MISMATCH
//   3  entry re-hashed and re-sealed, successor not      -> PREV_HASH_MISMATCH
//   4a middle slot zeroed -> SLOT_AFTER_EMPTY            4b last slot of a full page zeroed -> LINK_INVALID (a page with a successor is not full)
//   5a two entries swapped -> ORDINAL_GAP                5b the link of page 0 points at page 2 -> LINK_INVALID
//   6  entry duplicated into the next slot               -> ORDINAL_DUPLICATE
//   7a the last entry of the tail page zeroed            -> CLEAN, and the verifier REPORTS the limit tail_truncation_within_page (not detectable without seals)
//   7b the last page unlinked                            -> PAGE_UNREACHED
//   8a prev_page_root of page 2 altered -> PAGE_ROOT_MISMATCH     8b chain uuid of page 1 altered -> CHAIN_UUID_MISMATCH
//   9a a forged chain (an entry changed, every hash/root recomputed, seals stale) -> SEAL_MISMATCH
//   9b the same with the seals recomputed too            -> CLEAN, the limit total_rewrite_undetectable is REPORTED (the honest limit, never claimed away)
//   10 the anchor's genesis hash differs                 -> ANCHOR_GENESIS_MISMATCH
//   11a an evicted payload (zeroed, bit 2, digest kept)  -> CLEAN, information PAYLOAD_EVICTED     11b zeroed payload without the bit -> PAYLOAD_DIGEST_MISMATCH
//   0  the untouched copy is clean
// NOT covered here (cause recorded): the catalog anchor row itself (missing / duplicate / invalid) cannot be mutated by raw bytes without
// re-sealing catalog pages; the production open's handling of those is read from the verification code only.
#include "native_audit_rig.hpp"
#include "growth_proof_main.hpp"

#include <algorithm>
#include <fcntl.h>
#include <map>

namespace {
namespace st = scratchbird::tests;
namespace au = scratchbird::tests::audit;
namespace gr = scratchbird::tests::growth;
namespace pg = scratchbird::storage::page;
namespace d = scratchbird::storage::disk;
using au::Bytes;
using C = pg::AuditChainCode;

struct Raw {
  std::filesystem::path path;
  std::uint32_t P = 0;
  Bytes Read(std::uint64_t off, std::size_t n) const {
    Bytes b;
    const int fd = ::open(path.c_str(), O_RDONLY);
    au::PReadAt(fd, off, b, n);
    ::close(fd);
    return b;
  }
  void Write(std::uint64_t off, const Bytes& b) const {
    const int fd = ::open(path.c_str(), O_WRONLY);
    (void)::pwrite(fd, b.data(), b.size(), static_cast<off_t>(off));
    ::fsync(fd);
    ::close(fd);
  }
  std::uint64_t Entry(std::uint64_t page, std::uint32_t slot) const { return page * P + 512 + 512ull * slot; }
  void ResealChecksum(std::uint64_t entry_off) const {
    auto e = Read(entry_off, 512);
    const auto h = au::Sha(Bytes(e.begin(), e.begin() + 504));
    std::copy_n(h.begin(), 8, e.begin() + 504);
    Write(entry_off, e);
  }
  // Recomputes digest, hash and checksum of the entry at `entry_off` (its prev hash field left as it is).
  void Rehash(std::uint64_t entry_off) const {
    auto e = Read(entry_off, 512);
    const auto pd = au::Sha(Bytes(e.begin() + 224, e.begin() + 352));
    std::copy(pd.begin(), pd.end(), e.begin() + 352);
    const auto h = au::EntryHash(e.data());
    std::copy(h.begin(), h.end(), e.begin() + 416);
    const auto c = au::Sha(Bytes(e.begin(), e.begin() + 504));
    std::copy_n(c.begin(), 8, e.begin() + 504);
    Write(entry_off, e);
  }
};

std::vector<std::uint64_t> OwnedPages(const std::filesystem::path& path, std::uint32_t P, const std::string& chain_hex) {
  std::vector<std::uint64_t> pages;
  const int fd = ::open(path.c_str(), O_RDONLY);
  const std::uint64_t n = std::filesystem::file_size(path) / P;
  Bytes head;
  for (std::uint64_t p = 0; p < n; ++p) {
    if (!au::PReadAt(fd, p * P, head, 512)) break;
    if (std::memcmp(head.data() + 128, "SBAUDC01", 8) == 0 && au::Hex(head.data() + 144, 16) == chain_hex) pages.push_back(p);
  }
  ::close(fd);
  return pages;
}

}  // namespace

int main(int argc, char** argv) {
  if (const int child = au::OracleChildMain(argc, argv); child >= 0) return child;
  const std::uint32_t S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r9_audit_tamper page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r9_audit_tamper");
  const auto created = fixture.Create();
  if (!created.ok) {
    std::printf("PROOF_RED r9_audit_tamper page_size=%u failures=1\nFIRST_FAILING_LINE create %s\n", S, created.code.c_str());
    return 1;
  }
  const std::string self = argv[0][0] == '/' ? std::string(argv[0]) : (std::filesystem::current_path() / argv[0]).string();
  const std::uint32_t slots = (S - 512) / 512;
  pg::AuditChainBinding base;
  std::string chain_hex;
  {  // the valid chain: at least four pages, four audited transactions with seals
    st::ProofFinding f;
    au::AuditRig rig(fixture.database_path());
    f.Require(rig.ok, "the rig opens and loads: " + rig.error);
    if (rig.ok) {
      std::uint64_t tag = 0;
      while (rig.chain->head().pages < 4 && f.ok) {
        ++tag;
        const auto txn = au::TestUuid(static_cast<unsigned>(tag));
        std::uint64_t first = 0, last = 0;
        pg::AuditHash last_hash{};
        for (unsigned i = 0; i < 3; ++i) {
          const auto r = rig.chain->Append(*rig.file.sink, rig.Request(i % 2 ? 18 : 17, txn, 200 + tag, static_cast<unsigned>(tag)));
          f.Require(r.ok(), "append");
          if (!r.ok()) break;
          if (i == 0) first = r.ordinal;
          last = r.ordinal;
          last_hash = r.entry_hash;
        }
        auto seal = rig.Request(2, txn, 200 + tag, static_cast<unsigned>(tag));
        pg::PackAuditSealPayload(3, first, last, last_hash, seal.entry.payload);
        f.Require(rig.chain->Append(*rig.file.sink, seal).ok(), "seal");
      }
      // The tail page must hold at least three entries so case 7a has one to remove and one left.
      while (rig.chain->head().tail_used < 3) (void)rig.chain->Append(*rig.file.sink, rig.Request(17, au::TestUuid(777), 777, 7));
      base = rig.binding;
      base.allocation_index = nullptr;
      base.issuer = nullptr;
      base.allocation_root.reset();
      base.read_only_database = true;
    }
    rig.Close();
    rep.Report("A5.0 a valid chain of at least four pages is built", f);
  }
  const auto pristine = au::ReadChain(fixture.database_path(), S);
  chain_hex = pristine.chain_hex;
  if (!pristine.ok() || pristine.pages.size() < 4) {
    std::printf("PROOF_RED r9_audit_tamper page_size=%u failures=1\nFIRST_FAILING_LINE the pristine chain is not valid or too short: %s\n", S, pristine.error.c_str());
    return 1;
  }
  const auto last_page = pristine.pages.back();
  const std::uint64_t P1 = pristine.pages[1].number, P0 = pristine.pages[0].number, P2 = pristine.pages[2].number;

  const auto run_case = [&](const std::string& name, const std::function<void(const Raw&)>& mutate, C expected, bool oracle_detects,
                            std::function<void(pg::AuditVerifyReport&, st::ProofFinding&)> extra = nullptr,
                            std::function<void(pg::AuditChainBinding&)> bind = nullptr) {
    st::ProofFinding f;
    const auto copy = fixture.CopyDatabaseTo("tamper-" + name + ".sdb");
    Raw raw{copy, S};
    mutate(raw);
    const auto before = st::NativeProofFixture::DigestOf(copy);
    pg::AuditVerifyReport report;
    {
      gr::OpenFile file(copy, false);
      f.Require(file.ok, "the copy opens: " + file.error);
      if (file.ok) {
        auto binding = base;
        if (bind) bind(binding);
        pg::AuditVerifyOptions options;
        options.chain_owned_pages = OwnedPages(copy, S, chain_hex);
        report = pg::VerifyAuditChain(*file.sink, binding, options);
        file.Close();
      }
    }
    const auto after = st::NativeProofFixture::DigestOf(copy);
    f.Require(before == after, "verification did not modify the file");
    f.Require(report.first_error == expected, "engine code " + std::string(pg::AuditChainCodeString(report.first_error)) + ", expected " +
                                                  std::string(pg::AuditChainCodeString(expected)));
    const auto run = au::RunOracleInNewProcess(self, copy, S);
    f.Require(run.ran, "the oracle child ran");
    if (oracle_detects) f.Require(!run.error.empty(), "the independent oracle flags the damage too");
    else f.Require(run.error.empty(), "the independent oracle accepts the chain-only content: " + run.error);
    if (extra) extra(report, f);
    std::error_code ec;
    std::filesystem::remove(copy, ec);
    rep.Report("A5." + name + " (" + std::string(pg::AuditChainCodeString(expected)) + ")", f);
  };

  run_case("0-control", [](const Raw&) {}, C::none, false, [](pg::AuditVerifyReport& r, st::ProofFinding& f) {
    f.Require(r.limits.size() == 3, "the clean verification reports its three limits");
  });
  run_case("1a-payload-flip", [&](const Raw& r) { auto e = r.Read(r.Entry(P1, 2) + 230, 1); e[0] ^= 1; r.Write(r.Entry(P1, 2) + 230, e); }, C::entry_checksum_invalid, true);
  run_case("1b-payload-flip-resealed", [&](const Raw& r) {
    auto e = r.Read(r.Entry(P1, 2) + 230, 1);
    e[0] ^= 1;
    r.Write(r.Entry(P1, 2) + 230, e);
    r.ResealChecksum(r.Entry(P1, 2));
  }, C::payload_digest_mismatch, true);
  run_case("2-txn-uuid-flip", [&](const Raw& r) {
    auto e = r.Read(r.Entry(P1, 2) + 50, 1);
    e[0] ^= 1;
    r.Write(r.Entry(P1, 2) + 50, e);
    r.ResealChecksum(r.Entry(P1, 2));
  }, C::entry_hash_mismatch, true);
  run_case("3-rehashed-successor-not", [&](const Raw& r) {
    auto e = r.Read(r.Entry(P1, 2) + 230, 1);
    e[0] ^= 1;
    r.Write(r.Entry(P1, 2) + 230, e);
    r.Rehash(r.Entry(P1, 2));
  }, C::prev_hash_mismatch, true, [&](pg::AuditVerifyReport& rp, st::ProofFinding& f) {
    f.Require(rp.walk.failing_ordinal == 1ull * slots + 3, "the break is reported at the SUCCESSOR ordinal " + std::to_string(rp.walk.failing_ordinal));
  });
  run_case("4a-middle-slot-removed", [&](const Raw& r) { r.Write(r.Entry(P1, 2), Bytes(512, 0)); }, C::slot_after_empty, true);
  run_case("4b-last-slot-of-full-page-removed", [&](const Raw& r) { r.Write(r.Entry(P0, slots - 1), Bytes(512, 0)); }, C::link_invalid, true);
  run_case("5a-two-entries-swapped", [&](const Raw& r) {
    const auto a = r.Read(r.Entry(P1, 2), 512), b = r.Read(r.Entry(P1, 3), 512);
    r.Write(r.Entry(P1, 2), b);
    r.Write(r.Entry(P1, 3), a);
  }, C::ordinal_gap, true);
  run_case("5b-link-points-at-page-2", [&](const Raw& r) {
    Bytes link(8, 0);
    for (int i = 0; i < 8; ++i) link[i] = static_cast<unsigned char>(P2 >> (8 * i));
    r.Write(P0 * S + 256, link);
  }, C::link_invalid, true);
  run_case("6-duplicate-entry", [&](const Raw& r) { r.Write(r.Entry(P1, 3), r.Read(r.Entry(P1, 2), 512)); }, C::ordinal_duplicate, true);
  run_case("7a-tail-entry-removed", [&](const Raw& r) { r.Write(r.Entry(last_page.number, last_page.used - 1), Bytes(512, 0)); }, C::none, false,
           [](pg::AuditVerifyReport& rp, st::ProofFinding& f) {
             f.Require(std::find(rp.limits.begin(), rp.limits.end(), pg::AuditVerifyLimit::tail_truncation_within_page) != rp.limits.end(),
                       "the verifier REPORTS the limit tail_truncation_within_page (removing the last entries of the last page is undetectable without seals)");
           });
  run_case("7b-last-page-unlinked", [&](const Raw& r) { r.Write(pristine.pages[pristine.pages.size() - 2].number * S + 256, Bytes(8, 0)); }, C::page_unreached, false);
  run_case("8a-prev-page-root-altered", [&](const Raw& r) { auto b = r.Read(P2 * S + 176, 1); b[0] ^= 1; r.Write(P2 * S + 176, b); }, C::page_root_mismatch, true);
  run_case("8b-chain-uuid-altered", [&](const Raw& r) { auto b = r.Read(P1 * S + 144, 1); b[0] ^= 1; r.Write(P1 * S + 144, b); }, C::chain_uuid_mismatch, true);

  // 9: forged chains. Re-encodes entries from ordinal 1 on with a changed payload in ordinal `target`, recomputing every hash link, every page root and
  // (9b only) every commit seal; the genesis entry is untouched, so the anchor check still passes.
  const auto forge = [&](const Raw& r, bool fix_seals) {
    std::vector<Bytes> entries;
    std::vector<std::uint64_t> where;
    for (const auto& page : pristine.pages)
      for (std::uint32_t s = 0; s < page.used; ++s) {
        entries.push_back(r.Read(r.Entry(page.number, s), 512));
        where.push_back(r.Entry(page.number, s));
      }
    const std::size_t target = 2;
    entries[target][224] ^= 0x55;
    au::Hash prev{};
    std::copy(entries[0].begin() + 416, entries[0].begin() + 448, prev.begin());
    struct T { std::uint64_t count = 0, first = 0, last = 0; au::Hash hash{}; };
    std::map<std::string, T> txns;
    std::vector<au::Hash> new_hash(entries.size());
    std::copy(prev.begin(), prev.end(), new_hash[0].begin());
    for (std::size_t i = 1; i < entries.size(); ++i) {
      auto& e = entries[i];
      const auto kind = au::Le16(e.data() + 6);
      const auto txn = au::Hex(e.data() + 48, 16);
      if (fix_seals && kind == 2) {
        const auto& t = txns[txn];
        auto put = [&](std::size_t off, std::uint64_t v) { for (int k = 0; k < 8; ++k) e[224 + off + k] = static_cast<unsigned char>(v >> (8 * k)); };
        put(0, t.count);
        put(8, t.first);
        put(16, t.last);
        for (int k = 0; k < 32; ++k) e[224 + 24 + k] = t.hash[k];
      }
      std::copy(prev.begin(), prev.end(), e.begin() + 384);
      const auto pd = au::Sha(Bytes(e.begin() + 224, e.begin() + 352));
      std::copy(pd.begin(), pd.end(), e.begin() + 352);
      const auto h = au::EntryHash(e.data());
      std::copy(h.begin(), h.end(), e.begin() + 416);
      const auto c = au::Sha(Bytes(e.begin(), e.begin() + 504));
      std::copy_n(c.begin(), 8, e.begin() + 504);
      prev = h;
      new_hash[i] = h;
      if (kind != 2 && !(au::Le64(e.data() + 48) == 0 && au::Le64(e.data() + 56) == 0)) {
        auto& t = txns[txn];
        if (t.count == 0) t.first = au::Le64(e.data() + 8);
        ++t.count;
        t.last = au::Le64(e.data() + 8);
        t.hash = h;
      }
    }
    for (std::size_t i = 0; i < entries.size(); ++i) r.Write(where[i], entries[i]);
    // page headers: prev_page_root and prev_page_last_entry_hash of every page after the first
    std::size_t at = 0;
    au::Hash prev_root{}, prev_last{};
    for (std::size_t p = 0; p < pristine.pages.size(); ++p) {
      const auto& page = pristine.pages[p];
      if (p > 0) {
        auto head = r.Read(page.number * S + 176, 64);
        std::copy(prev_root.begin(), prev_root.end(), head.begin());
        std::copy(prev_last.begin(), prev_last.end(), head.begin() + 32);
        r.Write(page.number * S + 176, head);
      }
      std::vector<au::Hash> leaves(new_hash.begin() + at, new_hash.begin() + at + page.used);
      at += page.used;
      prev_root = au::PageRoot(leaves);
      prev_last = leaves.back();
    }
  };
  run_case("9a-forged-chain-stale-seals", [&](const Raw& r) { forge(r, false); }, C::seal_mismatch, false);
  run_case("9b-forged-chain-seals-recomputed", [&](const Raw& r) { forge(r, true); }, C::none, false,
           [](pg::AuditVerifyReport& rp, st::ProofFinding& f) {
             f.Require(std::find(rp.limits.begin(), rp.limits.end(), pg::AuditVerifyLimit::total_rewrite_undetectable) != rp.limits.end(),
                       "the limit total_rewrite_undetectable is REPORTED: a consistent rewrite of the chain is not detectable locally");
           });
  run_case("10-anchor-genesis-differs", [](const Raw&) {}, C::anchor_genesis_mismatch, false, nullptr, [](pg::AuditChainBinding& b) {
    auto h = *b.anchor_genesis_hash;
    h[3] ^= 1;
    b.anchor_genesis_hash = h;
  });
  run_case("11a-evicted-payload", [&](const Raw& r) {
    const auto off = r.Entry(P1, 2);
    r.Write(off + 224, Bytes(128, 0));
    auto flags = r.Read(off + 40, 1);
    flags[0] |= 0x04;
    r.Write(off + 40, flags);
    r.ResealChecksum(off);
  }, C::none, false, [](pg::AuditVerifyReport& rp, st::ProofFinding& f) {
    const auto evicted = std::count_if(rp.findings.begin(), rp.findings.end(), [](const auto& x) { return x.code == C::info_payload_evicted; });
    f.Require(evicted == 1, "the evicted entry is reported as information PAYLOAD_EVICTED");
  });
  run_case("11b-zeroed-payload-without-the-bit", [&](const Raw& r) {
    const auto off = r.Entry(P1, 2);
    r.Write(off + 224, Bytes(128, 0));
    r.ResealChecksum(off);
  }, C::payload_digest_mismatch, true);
  return rep.Finish("r9_audit_tamper", S, fixture);
}
