// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R0_GROWTH_MAP_READER_MATRIX (tests.md A3; growth step S2; owner Q2 = map format v2).
//
// The two allocation-chain readers at page size S, run on the same mutated copies of a production-created file, must give the SAME accept/refuse
// verdict (differential): the writer's walker (AllocationMapChain::Load, bounded by page zero's total) and the open path's reader
// (ReadNativeAllocationChainFromOpenDevice). Cases (a-m of tests.md A3), each built by editing a COPY of the created file's map pages:
//   a pristine v2 | b the same file re-encoded as version 1 (short last map) | c the last map covers beyond-extent slots, counts exclude them |
//   d an orphan link on the last map to a page at/after the total is ignored | e chain covers less than the total | f a map's format total above page
//   zero's | g format totals decreasing | h a link at a non-last position to a page at/after the total | i a cycle | j two creators on one map |
//   k a map created by another operation in the middle is accepted | l a version-2 page whose slot count is not C | m a beyond-extent slot that is
//   not free / carries record bytes.
// Each reader's exact error enum is asserted. The independent oracle (raw bytes) agrees on accept/refuse for the structural cases it models. Copies
// are removed; the proof ends by asserting only the database file exists.
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"
#include "native_common_page_header.hpp"

#include <filesystem>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
namespace fs = std::filesystem;
using gr::u64;
using u32 = std::uint32_t;
using NE = pg::NativeAllocationError;
using AW = pg::AllocationWriteError;
using NS = pg::NativeAllocationState;

// Totals with at least two maps at every size (the sizes with one map would make most cases unconstructible).
u64 MatrixTotal(u32 S) { return gr::TwoMapTotal(S); }

struct Verdict {
  bool opened = false;
  bool walker_ok = false, reader_ok = false;
  AW walker_error = AW::none;
  NE walker_map_error = NE::none, reader_error = NE::none;
  u64 walker_free = 0, reader_free = 0, reader_total_states = 0;
};
Verdict Run(const fs::path& path) {
  Verdict v;
  gr::OpenFile file(path, false);
  if (!file.ok) return v;
  v.opened = true;
  const auto loaded = pg::AllocationMapChain::Load(*file.sink, file.binding);
  v.walker_ok = loaded.ok();
  v.walker_error = loaded.error;
  v.walker_map_error = loaded.map_error;
  if (loaded.ok()) v.walker_free = loaded.chain->free_slots();
  const auto read = pg::ReadNativeAllocationChainFromOpenDevice(file.device, file.bootstrap(), 64ull << 20);
  v.reader_ok = read.ok();
  v.reader_error = read.error;
  if (read.ok()) {
    v.reader_free = read.state_counts[0];
    for (const auto n : read.state_counts) v.reader_total_states += n;
  }
  return v;
}
void Patch(const fs::path& path, u64 offset, const std::vector<unsigned char>& bytes) {
  const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
  if (fd >= 0) {
    (void)::pwrite(fd, bytes.data(), bytes.size(), static_cast<off_t>(offset));
    ::close(fd);
  }
}
std::vector<unsigned char> Page(const fs::path& path, u64 page, u32 S) {
  std::vector<unsigned char> image;
  gr::PRead(path, page * S, image, S);
  return image;
}
void PutLe64(std::vector<unsigned char>& b, std::size_t at, u64 v) {
  for (int i = 0; i < 8; ++i) b[at + i] = static_cast<unsigned char>(v >> (8 * i));
}
const char* Name(NE e) {
  switch (e) {
    case NE::none: return "none";
    case NE::invalid_family: return "invalid_family";
    case NE::invalid_identity: return "invalid_identity";
    case NE::invalid_range: return "invalid_range";
    case NE::invalid_reference: return "invalid_reference";
    case NE::chain_mismatch: return "chain_mismatch";
    case NE::counter_mismatch: return "counter_mismatch";
    case NE::beyond_extent_slot_used: return "beyond_extent_slot_used";
    case NE::map_not_full_coverage: return "map_not_full_coverage";
    default: return "other";
  }
}
}  // namespace

int main(int argc, char** argv) {
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r0_growth_map_reader_matrix page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r0_growth_map_reader_matrix");
  const u64 T = MatrixTotal(S);
  const auto created = fixture.Create(T);
  if (!created.ok) {
    std::printf("A3.0 FAIL create refused: %s %s\nPROOF_RED page_size=%u\n", created.code.c_str(), created.detail.c_str(), S);
    return 1;
  }
  const u64 C = gr::OracleSlotsPerPage(S);
  gr::OracleChain pristine;
  u64 total = 0;
  {
    gr::OpenFile file(fixture.database_path(), false);
    if (!file.ok) {
      std::printf("A3.0 FAIL open\n");
      return 1;
    }
    total = file.zero.total_pages;
    pristine = gr::OracleReadChain(fixture.database_path(), S, file.allocation_root.page_number, total);
  }
  if (!pristine.ok() || pristine.maps.size() < 2 || total % C == 0) {
    std::printf("A3.0 FAIL the base file needs >= 2 maps and beyond-extent slots (maps=%zu error=%s)\n", pristine.maps.size(), pristine.error.c_str());
    return 1;
  }
  const auto& maps = pristine.maps;
  const std::size_t last = maps.size() - 1;
  std::vector<fs::path> copies;
  int copy_no = 0;
  const auto make_copy = [&] {
    const auto p = fixture.CopyDatabaseTo("matrix_copy_" + std::to_string(++copy_no) + ".bin");
    copies.push_back(p);
    return p;
  };
  const auto drop = [&](const fs::path& p) { std::error_code e; fs::remove(p, e); };
  const auto both = [&](st::ProofFinding& f, const std::string& what, const Verdict& v, bool accept, NE walker_expect, NE reader_expect) {
    f.Require(v.opened, what + ": the copy opens (page zero intact)");
    f.Require(v.walker_ok == accept && v.reader_ok == accept,
              what + ": both readers " + (accept ? "accept" : "refuse") + " (walker " + (v.walker_ok ? "accepts" : "refuses") + ", open-path " + (v.reader_ok ? "accepts" : "refuses") + ")");
    if (!accept) {
      f.Require(v.walker_map_error == walker_expect, what + ": walker error " + Name(v.walker_map_error) + ", expected " + Name(walker_expect));
      f.Require(v.reader_error == reader_expect, what + ": open-path error " + Name(v.reader_error) + ", expected " + Name(reader_expect));
    }
  };

  {  // a, c
    st::ProofFinding f;
    const auto v = Run(fixture.database_path());
    both(f, "a pristine v2", v, true, NE::none, NE::none);
    f.Require(v.walker_free == pristine.free_live && v.reader_free == pristine.free_live, "a: free counts equal the oracle's (" + std::to_string(pristine.free_live) + ")");
    f.Require(pristine.beyond_slots == maps.size() * C - total && pristine.beyond_slots > 0, "c: the last map covers beyond-extent slots");
    f.Require(v.reader_total_states == total, "c: the open-path state counts add up to page zero's total (beyond-extent slots excluded)");
    f.Require(v.walker_free == v.reader_free, "c: the readers' free counts are equal");
    rep.Report("A3.a/c pristine v2 file; beyond-extent slots excluded from counts", f);
  }
  {  // b: version 1
    st::ProofFinding f;
    const auto p = make_copy();
    bool built = true;
    for (const auto& m : maps) {
      auto image = Page(p, m.page, S);
      std::vector<NS> states(C);
      std::vector<pg::NativeAllocationRecord> records(C);
      const auto decoded = pg::DecodeAllocationMapInplaceInto(image, states, records, nullptr);
      if (!decoded.ok()) {
        built = false;
        break;
      }
      const auto& map = decoded.view->map;
      pg::AllocationMapInplaceFormat fmt;
      fmt.header = map.header;
      fmt.object_uuid = map.object_uuid;
      fmt.sequence = decoded.view->sequence;
      fmt.first_page = map.first_page;
      fmt.slots = static_cast<u32>(std::min<u64>(C, total - map.first_page));
      fmt.total_pages = total;
      fmt.creator_transaction_uuid = map.creator_transaction_uuid;
      fmt.creator_local_transaction_id = map.creator_local_transaction_id;
      fmt.next_page = decoded.view->next_page;
      fmt.next_generation = decoded.view->next_generation;
      fmt.family_version = 1;
      std::vector<unsigned char> v1(S);
      const auto enc = pg::EncodeAllocationMapInplacePage(fmt, std::span<const NS>(states).first(fmt.slots), map.records, v1);
      if (enc != NE::none) {
        built = false;
        break;
      }
      Patch(p, m.page * S, v1);
    }
    f.Require(built, "b: every map re-encodes as version 1 (short last map)");
    if (built) {
      const auto v = Run(p);
      both(f, "b version-1 file", v, true, NE::none, NE::none);
      f.Require(v.walker_free == pristine.free_live && v.reader_free == pristine.free_live, "b: the v1 file has the same free count");
      f.Require(v.reader_total_states == total, "b: the v1 file's states add up to the total");
      const auto o = gr::OracleReadChain(p, S, maps[0].page, total);
      f.Require(o.ok() && o.maps[last].version == 1 && o.maps[last].slots == total - o.maps[last].first_page && o.beyond_slots == 0, "b: the oracle reads a v1 file with a short last map");
    }
    rep.Report("A3.b version-1 file (short last map) stays readable", f);
    drop(p);
  }
  {  // d: orphan link on the last map
    st::ProofFinding f;
    const auto p = make_copy();
    auto image = Page(p, maps[last].page, S);
    const auto edit = pg::SetAllocationMapInplaceNext(image, total + 3, 1, total);
    f.Require(edit.ok() && edit.changed, "d: the link edit applies");
    Patch(p, maps[last].page * S + edit.unit_offset, std::vector<unsigned char>(image.begin() + edit.unit_offset, image.begin() + edit.unit_offset + 512));
    const auto v = Run(p);
    both(f, "d orphan link on the last map", v, true, NE::none, NE::none);
    f.Require(v.walker_free == pristine.free_live && v.reader_free == pristine.free_live, "d: the link changes nothing the readers count");
    f.Require(gr::OracleReadChain(p, S, maps[0].page, total).ok(), "d: the oracle ignores the link too");
    rep.Report("A3.d an unpublished link on the last map is ignored", f);
    drop(p);
  }
  {  // e: chain short
    st::ProofFinding f;
    const auto p = make_copy();
    auto image = Page(p, maps[0].page, S);
    std::vector<unsigned char> zero16(16, 0);
    Patch(p, maps[0].page * S + 256, zero16);
    both(f, "e chain covers less than the total", Run(p), false, NE::invalid_range, NE::counter_mismatch);
    f.Require(!gr::OracleReadChain(p, S, maps[0].page, total).ok(), "e: the oracle refuses");
    rep.Report("A3.e the chain stops short of the total", f);
    drop(p);
  }
  {  // f: a map's format total above page zero's
    st::ProofFinding f;
    const auto p = make_copy();
    std::vector<unsigned char> b(8);
    PutLe64(b, 0, total + 1);
    Patch(p, maps[last].page * S + 128 + 56, b);
    both(f, "f format total above page zero's", Run(p), false, NE::chain_mismatch, NE::chain_mismatch);
    f.Require(!gr::OracleReadChain(p, S, maps[0].page, total).ok(), "f: the oracle refuses");
    rep.Report("A3.f format total above page zero's total", f);
    drop(p);
  }
  {  // g: decreasing
    st::ProofFinding f;
    const auto p = make_copy();
    std::vector<unsigned char> b(8);
    PutLe64(b, 0, total - 1);
    Patch(p, maps[1].page * S + 128 + 56, b);
    both(f, "g decreasing format totals", Run(p), false, NE::chain_mismatch, NE::chain_mismatch);
    f.Require(!gr::OracleReadChain(p, S, maps[0].page, total).ok(), "g: the oracle refuses");
    rep.Report("A3.g format totals decrease along the chain", f);
    drop(p);
  }
  {  // h: link at a non-last position to a page at/after the total
    st::ProofFinding f;
    const auto p = make_copy();
    std::vector<unsigned char> b(16, 0);
    PutLe64(b, 0, total + 5);
    PutLe64(b, 8, 1);
    Patch(p, maps[0].page * S + 256, b);
    both(f, "h a non-last link beyond the total", Run(p), false, NE::chain_mismatch, NE::invalid_range);
    f.Require(!gr::OracleReadChain(p, S, maps[0].page, total).ok(), "h: the oracle refuses");
    rep.Report("A3.h a non-last link at/after the total", f);
    drop(p);
  }
  {  // i: cycle
    st::ProofFinding f;
    const auto p = make_copy();
    std::vector<unsigned char> b(16, 0);
    if (maps.size() >= 3) {
      PutLe64(b, 0, maps[0].page);
      PutLe64(b, 8, 1);
      Patch(p, maps[1].page * S + 256, b);
      both(f, "i cycle map1 -> map0", Run(p), false, NE::chain_mismatch, NE::chain_mismatch);
    } else {
      PutLe64(b, 0, maps[0].page);
      PutLe64(b, 8, 1);
      Patch(p, maps[0].page * S + 256, b);
      both(f, "i self link map0 -> map0", Run(p), false, NE::invalid_reference, NE::invalid_reference);
    }
    f.Require(!gr::OracleReadChain(p, S, maps[0].page, total).ok(), "i: the oracle refuses");
    rep.Report("A3.i duplicate map page / cycle", f);
    drop(p);
  }
  {  // j: two creators
    st::ProofFinding f;
    const auto p = make_copy();
    std::vector<unsigned char> op(16, 0);
    op[0] = 1;
    op[6] = 0x70;
    op[8] = 0x80;
    Patch(p, maps[0].page * S + 128 + 88, op);  // an operation creator beside the transaction creator
    both(f, "j two creators on one map", Run(p), false, NE::invalid_identity, NE::invalid_identity);
    rep.Report("A3.j two creators on one map", f);
    drop(p);
  }
  {  // k: map created by a different operation in the middle (nil transaction)
    st::ProofFinding f;
    const auto p = make_copy();
    std::vector<unsigned char> clear(24, 0);
    Patch(p, maps[1].page * S + 128 + 64, clear);  // transaction uuid + local id -> nil
    std::vector<unsigned char> op(16, 0);
    op[0] = 2;
    op[6] = 0x70;
    op[8] = 0x80;
    op[15] = 9;
    Patch(p, maps[1].page * S + 128 + 88, op);
    const auto v = Run(p);
    both(f, "k a growth-created map in the middle", v, true, NE::none, NE::none);
    f.Require(v.walker_free == pristine.free_live && v.reader_free == pristine.free_live, "k: counts unchanged");
    f.Require(gr::OracleReadChain(p, S, maps[0].page, total).ok(), "k: the oracle accepts a middle map with another creator");
    rep.Report("A3.k maps may have different creators (OLD: refused)", f);
    drop(p);
  }
  {  // l: slots != C in a v2 page
    st::ProofFinding f;
    const auto p = make_copy();
    std::vector<unsigned char> b{static_cast<unsigned char>(C - 1), 0, 0, 0};
    Patch(p, maps[0].page * S + 128 + 12, b);
    both(f, "l version-2 page with slots != C", Run(p), false, NE::invalid_family, NE::invalid_family);
    rep.Report("A3.l a version-2 map without full coverage", f);
    drop(p);
  }
  {  // m: beyond-extent slot that is not free / carries a (leftover) record: structurally valid, so the codec accepts and the READERS refuse
    st::ProofFinding f;
    const u64 slot = total - maps[last].first_page;  // the first slot past the total
    const auto forge = [&](const fs::path& p, bool allocate) {
      auto image = Page(p, maps[last].page, S);
      pg::NativeAllocationRecord r;
      r.page_number = maps[last].first_page + slot;
      std::vector<unsigned char> id(16, 0);
      id[0] = 5;
      id[6] = 0x70;
      id[8] = 0x80;
      for (int k = 0; k < 4; ++k) {
        id[15] = static_cast<unsigned char>(k + 1);
        scratchbird::core::platform::Uuid u;
        std::copy(id.begin(), id.end(), u.bytes.begin());
        (k == 0 ? r.allocation_uuid : k == 1 ? r.page_uuid : k == 2 ? r.owner_uuid : r.creator_operation_uuid) = u;
      }
      r.page_generation = 1;
      r.page_type = 1;
      const auto w = pg::WriteAllocationMapInplaceRecord(image, static_cast<u32>(slot), r);
      if (!w.ok()) return false;
      if (allocate && !pg::SetAllocationMapInplaceAllocated(image, static_cast<u32>(slot)).ok()) return false;
      Patch(p, maps[last].page * S, image);
      return true;
    };
    {
      const auto p = make_copy();
      f.Require(forge(p, true), "m: an allocated slot with a valid record past the total is forged");
      both(f, "m beyond-extent slot allocated with a record", Run(p), false, NE::beyond_extent_slot_used, NE::beyond_extent_slot_used);
      f.Require(!gr::OracleReadChain(p, S, maps[0].page, total).ok(), "m: the oracle refuses");
      drop(p);
    }
    {
      const auto p = make_copy();
      f.Require(forge(p, false), "m: a leftover record over a free slot past the total is forged");
      both(f, "m beyond-extent slot with a leftover record", Run(p), false, NE::beyond_extent_slot_used, NE::beyond_extent_slot_used);
      f.Require(!gr::OracleReadChain(p, S, maps[0].page, total).ok(), "m: the oracle refuses record bytes");
      drop(p);
    }
    rep.Report("A3.m a beyond-extent slot is never capacity or an allocation", f);
  }
  for (const auto& p : copies) drop(p);
  return rep.Finish("r0_growth_map_reader_matrix", S, fixture);
}
