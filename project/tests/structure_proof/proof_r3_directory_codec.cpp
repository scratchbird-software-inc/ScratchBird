// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R3_DIRECTORY_CODEC (tests.md C4 a-l, n; filespace catalog P2; owner decisions 2026-12-06 Q1).
//
// The in-place directory codec SBFDIR03 at holder page size S, judged by the independent raw-byte oracle (tests/support/native_directory_oracle.hpp):
//   C4.a slots per page = floor((S-512)/256) (14/30/62/126/254/510); a full page encodes, one more record is refused.
//   C4.b the slot FNV covers bytes 0..247: every single-byte flip of an occupied slot (bytes 0..255) is `slot_torn`, and the oracle agrees the FNV fails.
//   C4.c a free slot is 256 zero bytes; clearing a slot restores zero; a flipped byte in a FREE slot is `slot_torn` too.
//   C4.d one slot write = ONE 512-byte unit: the edit changes bytes inside exactly one aligned unit, reports the preimage, and the old AND the new page decode.
//   C4.e torn unit at byte {0,128,255,256,383,511}: per slot the oracle's verdict (valid / FNV fails) equals the engine's; a valid slot is the old or the new
//        record, never a third state.
//   C4.f duplicate filespace UUID, duplicate locator UUID, duplicate page-zero UUID: three distinct refusals.
//   C4.h a record whose profile and page size disagree, an unregistered role/state, nil locator for a non-primary: refused.
//   C4.i/j the successor link is written once; the same link again is a no-op; a different one is `link_rewrite`; the page decodes the link.
//   C4.k a record beyond a gap (slots 0 and 5 occupied) is read: there is no count field.
//   C4.l unknown flag bits refused; the 36 (holder size x member profile) record pairs encode, oracle-read and decode equal.
//   C4.n caller-backed decode equals the owning decode.
//   Z.1 only the database file exists.
// Recorded limits: heap-free behaviour and the 6x6 chain pairs with fault injection stay in native_filespace_directory_test (allocation hooks live there).
#include "growth_proof_main.hpp"
#include "native_growth_test_support.hpp"
#include "../support/native_directory_proof_support.hpp"

#include <algorithm>
#include <cstring>
#include <set>

namespace {
namespace st = scratchbird::tests;
namespace gr = scratchbird::tests::growth;
namespace dir = scratchbird::tests::directory;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
using E = pg::NativeDirectoryError;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using Bytes = std::vector<unsigned char>;

struct Env {
  u32 S = 0;
  d::FilespaceBootstrap holder;
  gr::IdSource ids;
  pg::NativeFilespaceDirectory Empty(u64 page_number = 5) {
    pg::NativeFilespaceDirectory page;
    page.header = {S, 9, holder.database_uuid, holder.filespace_uuid, ids.Next(), page_number, 1, 0, holder.page_size_profile_uuid};
    page.object_uuid = ids.Next();
    page.directory_generation = 1;
    page.creator_transaction_uuid = ids.Next();
    page.creator_local_transaction_id = 1;
    return page;
  }
  pg::NativeFilespaceDirectoryRecord Record(unsigned member_profile = 0, unsigned role = 5, unsigned state = 1) {
    pg::NativeFilespaceDirectoryRecord r;
    const auto& profile = d::kCanonicalFilespacePageProfiles[member_profile % 6];
    r.bootstrap.database_uuid = holder.database_uuid;
    r.bootstrap.filespace_uuid = ids.Next();
    r.bootstrap.page_size_profile_uuid = profile.uuid;
    r.bootstrap.page_size_bytes = profile.page_size_bytes;
    r.bootstrap.checksum_profile_uuid = d::kNativeBootstrapIntegrityProfile;
    r.bootstrap.filespace_role = static_cast<std::uint16_t>(role);
    r.bootstrap.lifecycle_state = static_cast<std::uint16_t>(state);
    r.locator_uuid = ids.Next();
    r.page_zero_uuid = ids.Next();
    r.page_zero_generation = 1;
    r.root_set_generation = 1;
    r.total_pages = 64;
    r.creation_request_uuid = ids.Next();
    r.state_generation = 1;
    if (role == 2 || role == 15) r.shadow_of_uuid = holder.filespace_uuid;
    return r;
  }
};

Bytes Encode(pg::NativeFilespaceDirectory page, E* error = nullptr) {
  const auto r = pg::EncodeNativeFilespaceDirectory(page);
  if (error) *error = r.error;
  return r.ok() ? Bytes(r.bytes.begin(), r.bytes.end()) : Bytes{};
}
// The engine's verdict on bytes, owning decode.
struct Decoded {
  E error = E::invalid_family;
  std::vector<pg::NativeFilespaceDirectoryRecord> records;
  std::optional<pg::NativeFilespaceDirectory> page;
};
Decoded Decode(const Bytes& b) {
  Decoded out;
  const auto r = pg::DecodeNativeFilespaceDirectory(b);
  out.error = r.error;
  if (r.ok()) {
    out.records = r.directory->records;
    out.page = *r.directory;
  }
  return out;
}
bool SameRecord(const pg::NativeFilespaceDirectoryRecord& a, const pg::NativeFilespaceDirectoryRecord& b) {
  return a.bootstrap.filespace_uuid == b.bootstrap.filespace_uuid && a.locator_uuid == b.locator_uuid && a.page_zero_uuid == b.page_zero_uuid &&
         a.total_pages == b.total_pages && a.state_generation == b.state_generation && a.bootstrap.lifecycle_state == b.bootstrap.lifecycle_state &&
         a.bootstrap.filespace_role == b.bootstrap.filespace_role && a.creation_request_uuid == b.creation_request_uuid &&
         a.shadow_of_uuid == b.shadow_of_uuid && a.mirror_state == b.mirror_state && a.physical_filespace_id == b.physical_filespace_id &&
         a.bootstrap.page_size_profile_uuid == b.bootstrap.page_size_profile_uuid && a.verification_epoch == b.verification_epoch;
}
}  // namespace

int main(int argc, char** argv) {
  const u32 S = st::ProofPageSizeFromArguments(argc, argv);
  if (!d::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r3_directory_codec page_size=%u\n", S);
  gr::Reporter rep;
  st::NativeProofFixture fixture(S, "r3_directory_codec");
  const auto created = fixture.Create(gr::SmallTotal(S));
  if (!created.ok) {
    std::printf("C4.0 FAIL create refused: %s %s\nPROOF_RED page_size=%u\n", created.code.c_str(), created.detail.c_str(), S);
    return 1;
  }
  const auto zero = gr::RawPageZero(fixture.database_path(), S);
  if (!zero) {
    std::printf("C4.0 FAIL page zero unreadable\nPROOF_RED page_size=%u\n", S);
    return 1;
  }
  Env env;
  env.S = S;
  env.holder = zero->bootstrap;
  const std::size_t slots = (S - 512) / 256;

  {  // C4.a
    st::ProofFinding f;
    static constexpr std::size_t expected[] = {14, 30, 62, 126, 254, 510};
    f.Require(pg::NativeDirectorySlotsPerPage(S) == slots && dir::SlotsPerPage(S) == slots, "C4.a engine and oracle slot arithmetic agree: " + std::to_string(slots));
    std::size_t idx = 0;
    for (std::size_t k = 0; k < 6; ++k) if (d::kCanonicalFilespacePageProfiles[k].page_size_bytes == S) idx = k;
    static constexpr std::size_t by_profile[] = {30, 62, 126, 254, 510, 14};  // table order: 8192, 16384, 32768, 65536, 131072, 4096
    f.Require(by_profile[idx] == slots && (slots == expected[0] || slots == expected[1] || slots == expected[2] || slots == expected[3] || slots == expected[4] || slots == expected[5]),
              "C4.a the slot count is one of 14/30/62/126/254/510 for this size");
    auto page = env.Empty();
    for (std::size_t i = 0; i < slots; ++i) page.records.push_back(env.Record(i % 6));
    E error;
    const auto full = Encode(page, &error);
    f.Require(error == E::none && full.size() == S, "C4.a a page of exactly " + std::to_string(slots) + " records encodes");
    const auto oracle = dir::ParsePage(full, S);
    f.Require(oracle.StructureOk() && oracle.Valid() == slots && oracle.Occupied() == slots, "C4.a the oracle reads every one of the " + std::to_string(slots) + " slots as valid");
    const auto decoded = Decode(full);
    f.Require(decoded.error == E::none && decoded.records.size() == slots, "C4.a the engine decodes all " + std::to_string(slots) + " records");
    f.Require(std::is_sorted(decoded.records.begin(), decoded.records.end(), [](const auto& a, const auto& b) { return a.bootstrap.filespace_uuid < b.bootstrap.filespace_uuid; }),
              "C4.a decoded records come back sorted by filespace UUID (slot order is not meaningful)");
    page.records.push_back(env.Record(0));
    Encode(page, &error);
    f.Require(error == E::invalid_family, "C4.a one more record than slots is refused (invalid_family)");
    rep.Report("C4.a slots per page and capacity", f);
  }

  {  // C4.b + C4.c
    st::ProofFinding f;
    // Known-answer vectors of FNV-1a 64 (the algorithm's published test vectors), against the engine's function AND the oracle's: a shared mistake in the constants would pass both.
    struct Kat { const char* text; std::uint64_t value; };
    for (const Kat k : {Kat{"", 0xcbf29ce484222325ull}, Kat{"a", 0xaf63dc4c8601ec8cull}, Kat{"foobar", 0x85944171f73967e8ull}}) {
      const auto* p = reinterpret_cast<const unsigned char*>(k.text);
      f.Require(pg::NativeDirectoryFnv1a64({p, std::strlen(k.text)}) == k.value, std::string("C4.b engine FNV-1a64 known answer for \"") + k.text + "\"");
      f.Require(dir::Fnv1a64(p, std::strlen(k.text)) == k.value, std::string("C4.b oracle FNV-1a64 known answer for \"") + k.text + "\"");
    }
    auto page = env.Empty();
    page.records.push_back(env.Record(0));
    page.records.push_back(env.Record(1));
    page.records.push_back(env.Record(2));
    const auto good = Encode(page);
    const auto o = dir::ParsePage(good, S);
    f.Require(o.StructureOk() && o.Valid() == 3, "C4.b the base page is valid for the oracle");
    unsigned flips_detected = 0, oracle_agrees = 0;
    for (std::size_t slot = 0; slot < 3; ++slot)
      for (std::size_t off = 0; off < 256; ++off) {
        auto bad = good;
        bad[dir::SlotOffset(slot) + off] ^= 0x5a;
        const auto r = Decode(bad);
        flips_detected += r.error == E::slot_torn;
        const auto ob = dir::ParsePage(bad, S);
        oracle_agrees += !ob.slots[slot].fnv_ok || !ob.slots[slot].reserved_zero;
      }
    f.Require(flips_detected == 3 * 256, "C4.b every single-byte flip in bytes 0..255 of an occupied slot is slot_torn (" + std::to_string(flips_detected) + "/768)");
    f.Require(oracle_agrees == 3 * 256, "C4.b the oracle independently finds the FNV (or the reserved bytes) failing for every one of them");
    // FNV covers exactly 0..247: recomputing it over a different span does not validate
    {
      auto bad = good;
      const auto at = dir::SlotOffset(0);
      dir::Wr(bad.data() + at + 248, 8, dir::Fnv1a64(bad.data() + at, 247));
      f.Require(Decode(bad).error == E::slot_torn, "C4.b an FNV over 247 bytes instead of 248 is refused");
    }
    // C4.c
    f.Require(std::all_of(o.slots.begin() + 3, o.slots.end(), [](const dir::Slot& s) { return s.free; }), "C4.c every unused slot is 256 zero bytes");
    for (std::size_t off : {std::size_t{0}, std::size_t{100}, std::size_t{248}, std::size_t{255}}) {
      auto bad = good;
      bad[dir::SlotOffset(slots - 1) + off] ^= 1;
      f.Require(Decode(bad).error == E::slot_torn, "C4.c a flipped byte " + std::to_string(off) + " in a FREE slot is slot_torn (a free slot is all zero)");
    }
    auto image = good;
    const auto cleared = pg::ClearNativeDirectorySlot(image, 1);
    f.Require(cleared.ok() && cleared.changed && dir::IsZero(image.data() + dir::SlotOffset(1), 256), "C4.c clearing a slot restores 256 zero bytes");
    f.Require(Decode(image).records.size() == 2, "C4.c the cleared page decodes with two records");
    const auto again = pg::ClearNativeDirectorySlot(image, 1);
    f.Require(again.error == E::slot_free, "C4.c clearing a free slot is its own refusal (slot_free)");
    const auto oob = pg::ClearNativeDirectorySlot(image, static_cast<std::uint32_t>(slots));
    f.Require(oob.error == E::slot_out_of_range, "C4.c a slot beyond the page is slot_out_of_range");
    rep.Report("C4.b/C4.c slot integrity and free slots", f);
  }

  {  // C4.d + C4.e
    st::ProofFinding f;
    for (std::size_t target : {std::size_t{0}, std::size_t{1}, std::size_t{2}, slots - 1}) {
      if (target >= slots) continue;
      auto page = env.Empty();
      auto first = env.Record(0);
      page.records.push_back(first);
      auto image = Encode(page);
      const auto old_image = image;
      pg::NativeFilespaceDirectoryRecord edited;
      if (target == 0) {
        edited = first;
        edited.bootstrap.lifecycle_state = 8;
        edited.state_generation = 2;
        edited.verification_epoch = 9;
      } else {
        edited = env.Record(1 + target % 5, 5, 7);
      }
      const auto edit = pg::WriteNativeDirectorySlot(image, static_cast<std::uint32_t>(target), edited);
      const std::string at = "slot " + std::to_string(target);
      f.Require(edit.ok() && edit.changed, "C4.d " + at + ": the edit succeeds and changes bytes");
      f.Require(edit.unit_offset % 512 == 0, "C4.d " + at + ": the unit is 512-aligned");
      std::size_t lo = image.size(), hi = 0;
      for (std::size_t i = 0; i < image.size(); ++i)
        if (image[i] != old_image[i]) { lo = std::min(lo, i); hi = std::max(hi, i); }
      f.Require(lo >= edit.unit_offset && hi < edit.unit_offset + 512, "C4.d " + at + ": every changed byte lies inside the ONE reported unit [" + std::to_string(edit.unit_offset) + ", +512)");
      f.Require(std::equal(edit.preimage.begin(), edit.preimage.end(), old_image.begin() + edit.unit_offset), "C4.d " + at + ": the reported preimage equals the old unit");
      const auto old_view = Decode(old_image), new_view = Decode(image);
      f.Require(old_view.error == E::none && new_view.error == E::none, "C4.d " + at + ": the old page and the new page both decode");
      f.Require(dir::ParsePage(old_image, S).Valid() == (target == 0 ? 1u : 1u) && dir::ParsePage(image, S).Valid() == (target == 0 ? 1u : 2u), "C4.d " + at + ": the oracle agrees: old valid, new valid");
      // C4.e: tear the unit at every listed byte
      for (std::size_t tear : {std::size_t{0}, std::size_t{128}, std::size_t{255}, std::size_t{256}, std::size_t{383}, std::size_t{511}}) {
        auto torn = old_image;
        std::copy(image.begin() + edit.unit_offset + tear, image.begin() + edit.unit_offset + 512, torn.begin() + edit.unit_offset + tear);
        const auto ov = dir::ParsePage(torn, S);
        const auto ev = Decode(torn);
        bool all_valid = true;
        for (const auto& s : ov.slots) all_valid = all_valid && (s.free || s.Valid());
        const std::string t = "C4.e " + at + " torn at " + std::to_string(tear);
        f.Require((ev.error == E::none) == all_valid, t + ": the engine accepts the page exactly when the oracle finds every slot valid (engine " + dir::ErrorName(ev.error) + ")");
        if (!all_valid) f.Require(ev.error == E::slot_torn, t + ": the damaged slot is slot_torn");
        if (all_valid) {
          const bool old_like = ev.records.size() == old_view.records.size() && std::equal(ev.records.begin(), ev.records.end(), old_view.records.begin(), SameRecord);
          const bool new_like = ev.records.size() == new_view.records.size() && std::equal(ev.records.begin(), ev.records.end(), new_view.records.begin(), SameRecord);
          f.Require(old_like || new_like, t + ": a page that decodes is the old page or the new page, never a third state");
        }
      }
    }
    rep.Report("C4.d/C4.e one slot write is one 512-byte unit; a torn unit is old, new or detected", f);
  }

  {  // C4.f + C4.h
    st::ProofFinding f;
    std::set<std::string> codes;
    const auto expect = [&](pg::NativeFilespaceDirectory page, E want, const std::string& what) {
      E got = E::none;
      Encode(page, &got);
      f.Require(got == want, "C4 " + what + ": encode refuses with " + dir::ErrorName(want) + " (got " + dir::ErrorName(got) + ")");
      codes.insert(dir::ErrorName(want));
    };
    {
      auto p = env.Empty(); auto a = env.Record(0), b = env.Record(1); b.bootstrap.filespace_uuid = a.bootstrap.filespace_uuid; p.records = {a, b};
      expect(p, E::duplicate_filespace, "C4.f two slots with one filespace UUID");
    }
    {
      auto p = env.Empty(); auto a = env.Record(0), b = env.Record(1); b.locator_uuid = a.locator_uuid; p.records = {a, b};
      expect(p, E::duplicate_locator, "C4.f two slots with one locator UUID");
    }
    {
      auto p = env.Empty(); auto a = env.Record(0), b = env.Record(1); b.page_zero_uuid = a.page_zero_uuid; p.records = {a, b};
      expect(p, E::invalid_record, "C4.f two slots with one page-zero UUID");
    }
    {  // C4.h profile/page-size mismatch
      auto p = env.Empty(); auto a = env.Record(0); a.bootstrap.page_size_bytes = a.bootstrap.page_size_bytes == 8192 ? 16384 : 8192; p.records = {a};
      expect(p, E::invalid_record, "C4.h profile UUID and page size disagree");
    }
    { auto p = env.Empty(); auto a = env.Record(0); a.bootstrap.filespace_role = 16; p.records = {a}; expect(p, E::invalid_record, "C4.h role 16 is not registered"); }
    { auto p = env.Empty(); auto a = env.Record(0); a.bootstrap.lifecycle_state = 0; p.records = {a}; expect(p, E::invalid_record, "C4.h state 0 is not registered"); }
    { auto p = env.Empty(); auto a = env.Record(0, 5); a.locator_uuid = {}; p.records = {a}; expect(p, E::invalid_record, "C4.h a non-primary slot with a nil locator UUID"); }
    { auto p = env.Empty(); auto a = env.Record(0, 1); a.locator_uuid = {}; a.creation_request_uuid = {}; p.records = {a}; E got; Encode(p, &got); f.Require(got == E::none, "C4.h the active primary may carry a nil locator and request"); }
    { auto p = env.Empty(); auto a = env.Record(0, 5); a.bootstrap.flags = 4; p.records = {a}; expect(p, E::invalid_record, "C4.l unknown flag bit 4 in the stamped flags"); }
    { auto p = env.Empty(); auto a = env.Record(0, 5); a.bootstrap.flags = 3; a.bootstrap.encryption_profile_uuid = env.ids.Next(); p.records = {a}; E got; Encode(p, &got); f.Require(got == E::none, "C4.l flags 3 with an encryption profile are legal"); }
    { auto p = env.Empty(); auto a = env.Record(0, 5); a.total_pages = 0; p.records = {a}; expect(p, E::invalid_record, "C4.h capacity floor 0"); }
    f.Require(codes.size() >= 3, "C4.f the refusals have distinct names");
    rep.Report("C4.f/C4.h/C4.l record and uniqueness refusals", f);
  }

  {  // C4.i/j next link + C4.k gap + C4.n caller-backed decode + 36 pairs
    st::ProofFinding f;
    auto page = env.Empty();
    page.records.push_back(env.Record(0));
    auto image = Encode(page);
    d::NativePageReference link{env.holder.filespace_uuid, 9, 1, env.holder.page_size_profile_uuid};
    const auto set = pg::SetNativeDirectoryNext(image, link);
    f.Require(set.ok() && set.changed && set.unit_offset == 0, "C4.i the link is written inside unit 0");
    f.Require(Decode(image).error == E::none && Decode(image).page->next && *Decode(image).page->next == link, "C4.i the page decodes with the link");
    const auto ov = dir::ParsePage(image, S);
    f.Require(ov.StructureOk() && ov.has_next && ov.next_page == 9 && ov.next_generation == 1, "C4.i the oracle reads the link and the family FNV still validates");
    const auto same = pg::SetNativeDirectoryNext(image, link);
    f.Require(same.ok() && !same.changed, "C4.j writing the same link again is a no-op");
    auto other = link;
    other.page_number = 10;
    f.Require(pg::SetNativeDirectoryNext(image, other).error == E::link_rewrite, "C4.j rewriting a different link is link_rewrite");
    auto self = link;
    self.page_number = 0;
    f.Require(pg::SetNativeDirectoryNext(image, self).error == E::invalid_reference, "C4.j a link to page 0 is invalid_reference");
    // C4.k: a gap
    auto gap_page = env.Empty();
    auto a = env.Record(0), b = env.Record(1);
    gap_page.records.push_back(a);
    auto gap = Encode(gap_page);
    const auto w = pg::WriteNativeDirectorySlot(gap, static_cast<std::uint32_t>(std::min<std::size_t>(5, slots - 1)), b);
    const auto gv = Decode(gap);
    f.Require(w.ok() && gv.error == E::none && gv.records.size() == 2, "C4.k a record beyond a gap of free slots is read (no used-count field)");
    // overwriting a slot of ANOTHER filespace is refused
    auto occupied = Encode(gap_page);
    f.Require(pg::WriteNativeDirectorySlot(occupied, 0, b).error == E::slot_occupied, "C4 a slot holding another filespace is slot_occupied");
    f.Require(pg::WriteNativeDirectorySlot(occupied, 1, a).error == E::duplicate_filespace, "C4 the same filespace in a second slot is duplicate_filespace");
    // C4.n caller-backed decode equals the owning decode
    std::vector<pg::NativeFilespaceDirectoryRecord> records(slots);
    std::vector<scratchbird::core::platform::Uuid> scratch(slots);
    const auto into = pg::DecodeNativeFilespaceDirectoryInto(gap, records, scratch);
    f.Require(into.ok() && into.directory->records.size() == 2 && SameRecord(into.directory->records[0], gv.records[0]) && SameRecord(into.directory->records[1], gv.records[1]),
              "C4.n the caller-backed decode returns the owning decode's records");
    std::vector<pg::NativeFilespaceDirectoryRecord> short_records(1);
    f.Require(pg::DecodeNativeFilespaceDirectoryInto(gap, short_records, scratch).error == E::resource_exhausted, "C4.n too few record slots is resource_exhausted, never a partial list");
    // 36 pairs
    unsigned pairs = 0;
    for (unsigned m = 0; m < 6; ++m) {
      auto p = env.Empty();
      p.records.push_back(env.Record(m, 5, 1));
      auto q = env.Record(m, 15, 1);
      p.records.push_back(q);
      E error;
      const auto bytes = Encode(p, &error);
      const auto ob = dir::ParsePage(bytes, S);
      bool ok = error == E::none && ob.StructureOk() && ob.Valid() == 2;
      if (ok) {
        const auto& profile = d::kCanonicalFilespacePageProfiles[m];
        for (const auto& s : ob.slots)
          if (!s.free) ok = ok && dir::SameId(s.profile, profile.uuid) && s.page_size == profile.page_size_bytes;
        const auto dv = Decode(bytes);
        ok = ok && dv.error == E::none && dv.records.size() == 2;
      }
      pairs += ok;
    }
    f.Require(pairs == 6, "C4 holder " + std::to_string(S) + " x all six member profiles: encode, oracle read (profile UUID and size), decode (" + std::to_string(pairs) + "/6)");
    rep.Report("C4.i/j/k/n link, gap, caller-backed decode, member profiles", f);
  }
  return rep.Finish("r3_directory_codec", S, fixture);
}
