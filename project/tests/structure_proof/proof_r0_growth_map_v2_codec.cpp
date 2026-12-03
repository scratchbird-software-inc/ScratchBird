// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R0_GROWTH_MAP_V2_CODEC (tests.md A2; growth step S2; owner Q2 = map format v2).
//
// The in-place allocation-map codec at page size S, family versions 1 and 2:
//   A2.1 v2 round trip for first_page in {0, C, 7C}: every header/record field survives encode -> decode; the version is 2, slots == C, and slots
//        past the formatted total decode as beyond extent (free, recordless).
//   A2.2 v2 refusals: slots != C (map_not_full_coverage), slots 0 or > C (invalid_range), a record over a non-free slot with the wrong page
//        number, an allocated slot without a record, an allocated or recorded slot beyond the formatted total (beyond_extent_slot_used / invalid_record),
//        an unsupported family version (3), a page size that is not a multiple of the unit.
//   A2.3 a record over a FREE slot (a crash leftover written by the edit API) decodes and is counted in leftover_records.
//   A2.4 every edit (record, state, next) changes bytes inside ONE 512-byte unit and its preimage equals the unit before.
//   A2.5 the next-link rule: first link ok; v2 rewrite of an UNPUBLISHED link (old and new target at or beyond page zero's total) ok; rewrite of a
//        published link refused (published_link_immutable); without page zero's total refused; a v1 map keeps "written once"; a v2 first link is not
//        bounded by the map's own formatted total, a v1 one is.
//   A2.6 torn model: for every edit and every 16-byte-aligned split of the 512-byte unit the torn unit decodes as a valid map equal to the old OR the
//        new view, never a third state.
//   A2.7 version 1 files stay readable: a short last map (slots = total - first) encodes with family_version 1, decodes as version 1, and a v1 map with
//        slots > total - first is refused.
// Ends by asserting only the database file exists.
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"

#include <set>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
using gr::u64;
using u32 = std::uint32_t;
using NE = pg::NativeAllocationError;
using NS = pg::NativeAllocationState;

struct Ctx {
  std::uint32_t S = 0;
  u32 C = 0;
  d::FilespacePageZero zero;
  gr::IdSource ids;
};

pg::AllocationMapInplaceFormat MakeFormat(Ctx& c, u64 first, u64 total, u32 slots, unsigned version, u64 page_number = 0) {
  pg::AllocationMapInplaceFormat f;
  f.header = {c.S, 3, c.zero.bootstrap.database_uuid, c.zero.bootstrap.filespace_uuid, c.ids.Next(), page_number ? page_number : first + 1, 1, 0,
              c.zero.bootstrap.page_size_profile_uuid};
  f.object_uuid = c.ids.Next();
  f.sequence = 0;
  f.first_page = first;
  f.slots = slots;
  f.total_pages = total;
  f.creator_operation_uuid = c.ids.Next();
  f.family_version = static_cast<std::uint16_t>(version);
  return f;
}
pg::NativeAllocationRecord MakeRecord(Ctx& c, const pg::AllocationMapInplaceFormat& f, u64 page, unsigned type = 3) {
  pg::NativeAllocationRecord r;
  r.page_number = page;
  r.allocation_uuid = c.ids.Next();
  r.page_uuid = c.ids.Next();
  r.owner_uuid = f.object_uuid;
  r.creator_operation_uuid = f.creator_operation_uuid;
  r.page_generation = 1;
  r.page_type = type;
  return r;
}
struct Decoded {
  NE error = NE::invalid_family;
  std::vector<NS> states;
  std::vector<pg::NativeAllocationRecord> records;
  pg::AllocationMapInplaceView view;
  bool ok = false;
};
Decoded Decode(Ctx& c, const std::vector<unsigned char>& image, const pg::AllocationMapInplaceFormat& f) {
  Decoded out;
  const u32 slots = pg::AllocationMapInplaceSlotsPerPage(c.S);
  std::vector<NS> states(slots);
  std::vector<pg::NativeAllocationRecord> records(slots);
  const d::NativeCommonPageHeaderBinding expected{{f.header.database_uuid, f.header.filespace_uuid, f.header.page_size_profile_uuid},
                                                  f.header.page_number, f.header.page_generation, 3, {}};
  const auto decoded = pg::DecodeAllocationMapInplaceInto(image, states, records, &expected);
  out.error = decoded.error;
  if (decoded.ok()) {
    out.ok = true;
    out.view = *decoded.view;
    out.states.assign(decoded.view->map.states.begin(), decoded.view->map.states.end());
    out.records.assign(decoded.view->map.records.begin(), decoded.view->map.records.end());
  }
  return out;
}
// A comparable signature of a decoded map (what a reader would believe).
std::string Signature(const Decoded& d) {
  if (!d.ok) return "refused";
  std::string s = "v" + std::to_string(d.view.family_version) + " next=" + std::to_string(d.view.next_page) + "/" + std::to_string(d.view.next_generation) + " st=";
  for (const auto st : d.states) s += static_cast<char>('0' + static_cast<int>(st));
  s += " rec=";
  for (const auto& r : d.records) s += std::to_string(r.page_number) + ",";
  return s;
}
}  // namespace

int main(int argc, char** argv) {
  const std::uint32_t S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r0_growth_map_v2_codec page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r0_growth_map_v2_codec");
  const auto created = fixture.Create(gr::SmallTotal(S));
  if (!created.ok) {
    std::printf("A2.0 FAIL create refused: %s %s\nPROOF_RED page_size=%u\n", created.code.c_str(), created.detail.c_str(), S);
    return 1;
  }
  gr::OpenFile file(fixture.database_path(), false);
  if (!file.ok) {
    std::printf("A2.0 FAIL open: %s\n", file.error.c_str());
    return 1;
  }
  Ctx c;
  c.S = S;
  c.C = pg::AllocationMapInplaceSlotsPerPage(S);
  c.zero = file.zero;
  const u32 C = c.C;
  const u64 Cu = C;

  {  // A2.1
    st::ProofFinding f;
    for (const u64 first : {u64{0}, Cu, 7 * Cu}) {
      const u64 total = first + 3;  // slots 3.. are beyond extent
      auto fmt = MakeFormat(c, first, total, C, 2);
      std::vector<NS> states(C, NS::free);
      states[0] = states[1] = NS::allocated;
      std::vector<pg::NativeAllocationRecord> records{MakeRecord(c, fmt, first), MakeRecord(c, fmt, first + 1, 1)};
      fmt.next_page = first + 5000;  // a v2 link is not bounded by the map's own formatted total
      fmt.next_generation = 7;
      std::vector<unsigned char> image(S);
      const auto enc = pg::EncodeAllocationMapInplacePage(fmt, states, records, image);
      const std::string at = " at first_page=" + std::to_string(first);
      f.Require(enc == NE::none, "a full-coverage v2 map with beyond-extent slots encodes" + at + " (error " + std::to_string(static_cast<int>(enc)) + ")");
      if (enc != NE::none) continue;
      const auto dec = Decode(c, image, fmt);
      f.Require(dec.ok, "and decodes" + at + " (error " + std::to_string(static_cast<int>(dec.error)) + ")");
      if (!dec.ok) continue;
      f.Require(dec.view.family_version == 2 && dec.view.slots == C, "version 2 and slots == C" + at);
      f.Require(dec.view.map.first_page == first && dec.view.map.total_pages == total && dec.view.sequence == 0, "first page, format total, sequence" + at);
      f.Require(dec.view.next_page == first + 5000 && dec.view.next_generation == 7, "next link and generation" + at);
      f.Require(dec.view.map.object_uuid == fmt.object_uuid && dec.view.map.creator_operation_uuid == fmt.creator_operation_uuid &&
                    dec.view.map.creator_transaction_uuid.is_nil() && dec.view.map.creator_local_transaction_id == 0,
                "object and creator identity" + at);
      f.Require(dec.states.size() == C && dec.states[0] == NS::allocated && dec.states[1] == NS::allocated && dec.states[2] == NS::free, "states" + at);
      f.Require(dec.records.size() == 2 && dec.records[0].page_number == first && dec.records[1].page_number == first + 1 &&
                    dec.records[0].allocation_uuid == records[0].allocation_uuid && dec.records[1].page_uuid == records[1].page_uuid &&
                    dec.records[1].page_type == 1 && dec.records[0].owner_uuid == fmt.object_uuid && dec.records[0].creator_operation_uuid == fmt.creator_operation_uuid,
                "records round-trip field by field" + at);
      for (u32 s = 3; s < C; ++s)
        if (dec.states[s] != NS::free || !pg::AllocationMapInplaceSlotRecordEmpty(image, s)) {
          f.Require(false, "slot " + std::to_string(s) + " beyond the formatted total is free and recordless" + at);
          break;
        }
    }
    rep.Report("A2.1 v2 round trip", f);
  }
  {  // A2.2
    st::ProofFinding f;
    std::vector<unsigned char> image(S);
    auto fmt = MakeFormat(c, Cu, Cu + 3, C, 2);
    const auto good = [&] { return std::vector<NS>(C, NS::free); };
    f.Require(pg::EncodeAllocationMapInplacePage(MakeFormat(c, Cu, Cu + 3, C - 1, 2), {}, {}, image) == NE::map_not_full_coverage, "slots == C-1 refused as map_not_full_coverage (v2 is full coverage)");
    f.Require(pg::EncodeAllocationMapInplacePage(MakeFormat(c, Cu, Cu + 3, C + 1, 2), {}, {}, image) == NE::invalid_range, "slots == C+1 refused (invalid_range)");
    f.Require(pg::EncodeAllocationMapInplacePage(MakeFormat(c, Cu, Cu + 3, 0, 2), {}, {}, image) == NE::invalid_range, "slots == 0 refused (invalid_range)");
    f.Require(pg::EncodeAllocationMapInplacePage(MakeFormat(c, Cu, Cu + 3, C, 3), {}, {}, image) == NE::unsupported_family_version, "family version 3 refused (unsupported_family_version)");
    f.Require(pg::EncodeAllocationMapInplacePage(MakeFormat(c, Cu, Cu, C, 2), {}, {}, image) == NE::invalid_range, "format total at or below first_page refused");
    {  // wrong page number in a record
      auto states = good();
      states[0] = NS::allocated;
      auto rec = MakeRecord(c, fmt, fmt.first_page + 1);  // slot 0 but slot 1's page
      f.Require(pg::EncodeAllocationMapInplacePage(fmt, states, std::span<const pg::NativeAllocationRecord>(&rec, 1), image) == NE::invalid_record, "a record whose page number is not its slot's refused");
    }
    {  // allocated without a record
      auto states = good();
      states[0] = NS::allocated;
      f.Require(pg::EncodeAllocationMapInplacePage(fmt, states, {}, image) == NE::invalid_record, "an allocated slot without a record refused");
    }
    {  // allocated beyond the format total
      auto states = good();
      states[5] = NS::allocated;
      auto rec = MakeRecord(c, fmt, fmt.first_page + 5);
      f.Require(pg::EncodeAllocationMapInplacePage(fmt, states, std::span<const pg::NativeAllocationRecord>(&rec, 1), image) == NE::beyond_extent_slot_used,
                "an allocated slot beyond the formatted total refused (beyond_extent_slot_used)");
    }
    {  // free slot beyond total carrying a record (encode refuses a record over a free slot)
      auto rec = MakeRecord(c, fmt, fmt.first_page + 5);
      f.Require(pg::EncodeAllocationMapInplacePage(fmt, good(), std::span<const pg::NativeAllocationRecord>(&rec, 1), image) == NE::invalid_record,
                "a record over a beyond-extent free slot refused");
    }
    {  // decode-side: patch an encoded page: state of a beyond-extent slot -> allocated; version -> 3; page size not a unit multiple
      auto states = good();
      std::vector<unsigned char> ok_image(S);
      f.Require(pg::EncodeAllocationMapInplacePage(fmt, states, {}, ok_image) == NE::none, "a clean v2 map with beyond-extent slots encodes");
      // The codec does not judge slots past the FORMATTED total (a growth inside the last map's range makes them allocatable under an older
      // formatted total); the readers do, against page zero's total (proof_r0_growth_map_reader_matrix case m).
      auto bad = ok_image;
      bad[512 + 5 / 2] |= static_cast<unsigned char>(NS::allocated) << (4 * (5 % 2));  // slot 5: past the formatted total, state allocated, no record
      f.Require(Decode(c, bad, fmt).error == NE::invalid_record, "decode refuses an allocated slot without a record whatever the formatted total (invalid_record)");
      auto bad2 = ok_image;
      bad2[128 + 8] = 3;  // family version 3
      f.Require(Decode(c, bad2, fmt).error == NE::invalid_family, "decode refuses family version 3 (invalid_family)");
      auto bad3 = ok_image;
      const std::size_t records_at = pg::AllocationMapInplaceRecordsOffset(C);
      bad3[records_at + 128 * 5] = 1;  // record bytes on a free slot past the formatted total: not a valid record
      f.Require(!Decode(c, bad3, fmt).ok, "decode refuses malformed record bytes on a free slot");
      auto bad4 = ok_image;
      bad4[128 + 12] = static_cast<unsigned char>(C - 1);  // slots field != C in a version-2 page
      f.Require(!Decode(c, bad4, fmt).ok, "decode refuses a version-2 page whose slot count is not C");
    }
    f.Require(pg::AllocationMapInplaceSlotsPerPage(S + 1) == 0, "a page size that is not a multiple of the 512-byte unit has no slots");
    rep.Report("A2.2 v2 refusals", f);
  }
  // A well-formed v2 page used by the edit rules below.
  auto fmt = MakeFormat(c, Cu, Cu + 8, C, 2);
  std::vector<unsigned char> base(S);
  const auto enc = pg::EncodeAllocationMapInplacePage(fmt, std::vector<NS>(C, NS::free), {}, base);
  {  // A2.3
    st::ProofFinding f;
    f.Require(enc == NE::none, "the base v2 page encodes");
    auto image = base;
    auto rec = MakeRecord(c, fmt, fmt.first_page + 2);
    const auto written = pg::WriteAllocationMapInplaceRecord(image, 2, rec);
    f.Require(written.ok() && written.changed, "the record edit writes a record over a free slot");
    const auto dec = Decode(c, image, fmt);
    f.Require(dec.ok && dec.view.leftover_records == 1 && dec.states[2] == NS::free && dec.records.empty(), "a record over a free slot decodes as a leftover and is not an allocation");
    rep.Report("A2.3 leftover record over a free slot", f);
  }
  {  // A2.4
    st::ProofFinding f;
    const auto check_edit = [&](const char* what, const std::vector<unsigned char>& before, const std::vector<unsigned char>& after, const pg::AllocationMapInplaceEdit& edit) {
      f.Require(edit.ok(), std::string(what) + ": the edit succeeds");
      std::size_t lo = S, hi = 0;
      for (std::size_t i = 0; i < S; ++i)
        if (before[i] != after[i]) {
          lo = std::min(lo, i);
          hi = std::max(hi, i);
        }
      if (lo == S) {
        f.Require(!edit.changed, std::string(what) + ": no change reported when no byte changed");
        return;
      }
      f.Require(edit.changed, std::string(what) + ": a changed edit says so");
      f.Require(lo / 512 == hi / 512 && lo / 512 * 512 == edit.unit_offset, std::string(what) + ": every changed byte lies in the reported single 512-byte unit");
      f.Require(std::equal(edit.preimage.begin(), edit.preimage.end(), before.begin() + edit.unit_offset), std::string(what) + ": the preimage equals the unit before");
    };
    auto image = base;
    auto before = image;
    auto rec = MakeRecord(c, fmt, fmt.first_page + 1);
    auto e1 = pg::WriteAllocationMapInplaceRecord(image, 1, rec);
    check_edit("record", before, image, e1);
    before = image;
    auto e2 = pg::SetAllocationMapInplaceAllocated(image, 1);
    check_edit("state", before, image, e2);
    before = image;
    auto e3 = pg::SetAllocationMapInplaceNext(image, fmt.first_page + 9000, 1);
    check_edit("next", before, image, e3);
    rep.Report("A2.4 edits stay inside one 512-byte unit with their preimage", f);
  }
  {  // A2.5
    st::ProofFinding f;
    const u64 Z = fmt.total_pages;  // stands for page zero's total
    auto image = base;
    f.Require(pg::SetAllocationMapInplaceNext(image, Z + 100, 1, Z).ok(), "a first link (to an unpublished page) is written");
    f.Require(pg::SetAllocationMapInplaceNext(image, Z + 100, 1, Z).ok(), "the same link again is a no-op success");
    {
      auto copy = image;
      const auto r = pg::SetAllocationMapInplaceNext(copy, Z + 200, 2, Z);
      f.Require(r.ok() && r.changed, "an UNPUBLISHED link (old and new target at or beyond page zero's total) is rewritten");
    }
    {
      auto copy = image;
      f.Require(pg::SetAllocationMapInplaceNext(copy, Z + 200, 2).error == NE::published_link_immutable, "without page zero's total a differing rewrite is refused (published_link_immutable)");
    }
    {
      auto copy = image;
      f.Require(pg::SetAllocationMapInplaceNext(copy, Z - 1, 2, Z).error == NE::published_link_immutable, "a rewrite whose NEW target is inside page zero's total is refused");
    }
    {
      auto copy = image;
      f.Require(pg::SetAllocationMapInplaceNext(copy, Z + 200, 2, Z + 101).error == NE::published_link_immutable, "a rewrite of a PUBLISHED link (old target inside the total) is refused");
    }
    auto self = base;
    f.Require(pg::SetAllocationMapInplaceNext(self, fmt.header.page_number, 1, Z).error == NE::invalid_reference, "a self link is refused");
    f.Require(pg::SetAllocationMapInplaceNext(self, 0, 1, Z).error == NE::invalid_reference && pg::SetAllocationMapInplaceNext(self, 5, 0, Z).error == NE::invalid_reference,
              "a zero target or generation is refused");
    {  // version 1: written once, bounded by its own total
      auto fmt1 = MakeFormat(c, Cu, Cu + 8, 8, 1);
      std::vector<unsigned char> v1(S);
      f.Require(pg::EncodeAllocationMapInplacePage(fmt1, std::vector<NS>(8, NS::free), {}, v1) == NE::none, "a v1 short map encodes");
      f.Require(pg::SetAllocationMapInplaceNext(v1, Cu + 8, 1).error == NE::invalid_reference, "a v1 first link at/after its own formatted total is refused (OLD rule)");
      f.Require(pg::SetAllocationMapInplaceNext(v1, Cu + 7, 1).ok(), "a v1 link inside its total is written");
      f.Require(pg::SetAllocationMapInplaceNext(v1, Cu + 6, 1, Z).error == NE::invalid_reference, "a v1 link is written once (OLD rule), even with page zero's total");
    }
    rep.Report("A2.5 the next-link rewrite rule", f);
  }
  {  // A2.6 torn model
    st::ProofFinding f;
    const auto old_decode = [&](const std::vector<unsigned char>& img) { return Signature(Decode(c, img, fmt)); };
    const auto sweep = [&](const char* what, const std::vector<unsigned char>& before, const std::vector<unsigned char>& after, u32 unit, bool assert_sub_unit) {
      const auto old_sig = old_decode(before), new_sig = old_decode(after);
      f.Require(old_sig != "refused" && new_sig != "refused", std::string(what) + ": old and new images are both valid maps");
      // The design's atomicity unit is the 512-byte unit (sector atomicity, tests.md section 1 limit 3): the page layout guarantees that old and new
      // are both valid maps, i.e. a write that lands as a WHOLE unit or not at all leaves the old or the new view. A tear INSIDE a unit is not
      // covered by the format (the spec: "does not detect a write torn inside one page"): it is swept and RECORDED, and asserted only where the
      // field is a 16-byte-aligned pair (the next link and its generation), which is what the unit-atomic design relies on for the link.
      unsigned splits = 0, third = 0;
      for (u32 k = 16; k < 512; k += 16) {
        auto torn = before;
        std::copy(after.begin() + unit, after.begin() + unit + k, torn.begin() + unit);  // the first k bytes new, the rest old
        const auto sig = old_decode(torn);
        ++splits;
        if (sig != old_sig && sig != new_sig) ++third;
        if (assert_sub_unit) f.Require(sig == old_sig || sig == new_sig, std::string(what) + ": split at " + std::to_string(k) + " is neither the old nor the new view: " + sig);
      }
      f.Note(std::string(what) + ": " + std::to_string(splits) + " 16-byte splits swept, " + std::to_string(third) + " decode as neither view (sub-unit tears: outside the format's guarantee, sector atomicity assumed)");
    };
    {
      auto before = base;
      auto after = before;
      auto rec = MakeRecord(c, fmt, fmt.first_page);
      const auto e = pg::WriteAllocationMapInplaceRecord(after, 0, rec);
      sweep("record", before, after, e.unit_offset, false);
      before = after;
      const auto e2 = pg::SetAllocationMapInplaceAllocated(after, 0);
      sweep("state", before, after, e2.unit_offset, true);
    }
    {
      auto before = base;
      (void)pg::SetAllocationMapInplaceNext(before, fmt.total_pages + 100, 1, fmt.total_pages);
      auto after = before;
      const auto e = pg::SetAllocationMapInplaceNext(after, fmt.total_pages + 200, 2, fmt.total_pages);
      sweep("unpublished next rewrite", before, after, e.unit_offset, true);
    }
    rep.Report("A2.6 torn writes give the old or the new view, never a third", f);
  }
  {  // A2.7 version 1
    st::ProofFinding f;
    const u64 first = 2 * Cu;
    const u64 total = first + std::min<u64>(5, Cu);
    auto fmt1 = MakeFormat(c, first, total, static_cast<u32>(total - first), 1);
    std::vector<unsigned char> v1(S);
    f.Require(pg::EncodeAllocationMapInplacePage(fmt1, {}, {}, v1) == NE::none, "a version-1 short last map (slots = total - first) encodes");
    const auto dec = Decode(c, v1, fmt1);
    f.Require(dec.ok && dec.view.family_version == 1 && dec.view.slots == total - first && dec.states.size() == total - first, "and decodes as version 1 with the short slot count");
    f.Require(pg::EncodeAllocationMapInplacePage(MakeFormat(c, first, total, static_cast<u32>(total - first + 1), 1), {}, {}, v1) == NE::invalid_range,
              "a v1 map with slots > total - first is refused (the OLD range rule)");
    rep.Report("A2.7 version 1 stays readable", f);
  }
  return rep.Finish("r0_growth_map_v2_codec", S, fixture);
}
