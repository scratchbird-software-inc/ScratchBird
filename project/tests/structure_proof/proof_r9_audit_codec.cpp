// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R9_AUDIT_CODEC (durable writers P1, tests.md A1; owner 2026-12-04).
//
// The audit chain page and entry codec at one page size S (no database: a pure unit proof, so it has no single-file step).
//   A1.1 slots per page 7/15/31/63/127/255 at 4096..131072; 0 for a size that is not a page-size profile; LocateAuditSlot boundaries
//   A1.2 an empty page formats, decodes (every family field), every slot empty, link zero
//   A1.3 every entry kind encodes and decodes equal; the hash and the checksum equal an INDEPENDENT recomputation written in this file
//   A1.4 boundary fit: fill all S slots, slot S is refused; ordinals continue across a linked second page
//   A1.5 every one of the 512 bytes of a valid entry flipped: refused, with the documented code per region (checksum first; and with the
//        checksum re-sealed: magic, version, kind, reserved, signature, payload digest, entry hash)
//   A1.6 header faults, each its own code
//   A1.7 geometry facts (offsets), torn slot at every prefix length, slot-after-empty, duplicate and gap, link on a page with room, edits are one unit
// Independent recomputation: SHA-256 of the entry's bytes via ComputeSha256Digest on a std::vector (not AuditEntryHash).
#include "audit_chain_page.hpp"
#include "hash_digest.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace {
namespace disk = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
using pg::AuditChainCode;
using pg::AuditEntry;
using pg::byte;
using pg::u16;
using pg::u32;
using pg::u64;
using pg::Uuid;
using C = AuditChainCode;

struct Finding {
  int failures = 0;
  std::string first;
  void Require(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::printf("  FAIL %s\n", what.c_str());
    if (first.empty()) first = what;
  }
};
std::string CodeOf(C c) { return std::string(pg::AuditChainCodeString(c)); }

Uuid V7(unsigned tag) {
  Uuid id;
  for (std::size_t i = 0; i < 16; ++i) id.bytes[i] = static_cast<byte>(0x10 + tag * 7 + i);
  id.bytes[6] = 0x70 | (id.bytes[6] & 0x0f);
  id.bytes[8] = 0x80 | (id.bytes[8] & 0x3f);
  return id;
}

std::vector<byte> Sha(const std::vector<byte>& bytes) {
  const auto r = scratchbird::core::hash::ComputeSha256Digest(bytes);
  if (!r.ok()) {
    std::printf("hash provider failure\n");
    std::exit(3);
  }
  return std::vector<byte>(r.digest.begin(), r.digest.end());
}
// Independent recomputation of the entry hash and the checksum from the raw entry bytes.
std::vector<byte> IndependentEntryHash(const std::vector<byte>& e) {
  std::vector<byte> in;
  const char domain[] = {'S', 'B', 'A', 'U', 'D', '1', 0, 'e', 'n', 't', 'r', 'y'};
  in.insert(in.end(), domain, domain + sizeof(domain));
  in.insert(in.end(), e.begin(), e.begin() + 40);
  in.push_back(static_cast<byte>(e[40] & ~byte{0x04}));  // the flags word is hashed with bit 2 (payload_evicted) cleared
  in.insert(in.end(), e.begin() + 41, e.begin() + 224);
  in.insert(in.end(), e.begin() + 352, e.begin() + 416);
  return Sha(in);
}
std::vector<byte> IndependentChecksum(const std::vector<byte>& e) {
  auto h = Sha(std::vector<byte>(e.begin(), e.begin() + 504));
  h.resize(8);
  return h;
}
void Reseal(std::vector<byte>& e) {  // a test-side re-seal of the checksum after a deliberate mutation
  const auto c = IndependentChecksum(e);
  std::copy(c.begin(), c.end(), e.begin() + 504);
}

AuditEntry MakeEntry(u16 kind, u64 ordinal, const pg::AuditHash& prev, unsigned tag) {
  AuditEntry e;
  e.kind = kind;
  e.ordinal = ordinal;
  e.entry_uuid = V7(tag);
  e.event_time_utc_us = 1'700'000'000'000'000ull + tag;
  e.flags = tag & 3;  // bit 2 (payload_evicted) is an eviction marker, set only by an evict
  e.outcome = static_cast<u16>(tag);
  e.transaction_uuid = V7(tag + 100);
  e.transaction_order = 5000 + tag;
  e.session_uuid = V7(tag + 101);
  e.principal_uuid = V7(tag + 102);
  e.agent_type_uuid = V7(tag + 103);
  e.agent_instance_uuid = V7(tag + 104);
  e.run_uuid = V7(tag + 105);
  e.subject_a_uuid = V7(tag + 106);
  e.subject_b_uuid = V7(tag + 107);
  e.diagnostic_uuid = V7(tag + 108);
  e.policy_uuid = V7(tag + 109);
  e.policy_generation = 40 + tag;
  for (std::size_t i = 0; i < 16; ++i) e.payload[i] = 0x0101010101010101ull * (tag + i + 1);
  e.prev_entry_hash = prev;
  return e;
}
std::vector<byte> Encode(const AuditEntry& e, C expect = C::none, Finding* f = nullptr) {
  std::vector<byte> b(512);
  std::span<byte, 512> out(b.data(), 512);
  const auto code = pg::EncodeAuditEntry(e, out);
  if (f) f->Require(code == expect, "encode code " + CodeOf(code) + " expected " + CodeOf(expect));
  return b;
}

disk::NativeCommonPageHeader Header(u32 size, u64 number) {
  disk::NativeCommonPageHeader h;
  h.page_size_bytes = size;
  h.page_type = pg::kAuditChainPageType;
  h.database_uuid = V7(1);
  h.filespace_uuid = V7(2);
  h.page_uuid = V7(static_cast<unsigned>(60 + number));
  h.page_number = number;
  h.page_generation = 1;
  h.page_size_profile_uuid = disk::FindCanonicalFilespacePageProfileForSize(size)->uuid;
  return h;
}
std::vector<byte> FormatPage(u32 size, u64 number, u64 sequence, u64 next = 0, C expect = C::none, Finding* f = nullptr) {
  pg::AuditPageFormat fmt;
  fmt.header = Header(size, number);
  fmt.chain_uuid = V7(9);
  fmt.sequence = sequence;
  fmt.next_page = next;
  std::vector<byte> image(size, 0xEE);
  const auto code = pg::FormatAuditChainPage(fmt, image);
  if (f) f->Require(code == expect, "format code " + CodeOf(code) + " expected " + CodeOf(expect));
  return image;
}

void FillPage(std::vector<byte>& image, u32 count, pg::AuditHash& prev, u64& ordinal, Finding& f) {
  for (u32 i = 0; i < count; ++i) {
    auto e = MakeEntry(17, ordinal, prev, static_cast<unsigned>(ordinal % 200));
    const auto bytes = Encode(e);
    const auto edit = pg::AppendAuditEntryBytes(image, ordinal, std::span<const byte, 512>(bytes.data(), 512));
    f.Require(edit.ok() && edit.changed, "append ordinal " + std::to_string(ordinal) + " " + CodeOf(edit.error));
    if (!edit.ok()) return;
    std::copy_n(bytes.begin() + 416, 32, prev.begin());
    ++ordinal;
  }
}
}  // namespace

int main(int argc, char** argv) {
  u32 S = 0;
  for (int i = 1; i + 1 < argc; ++i)
    if (std::string(argv[i]) == "--page-size") S = static_cast<u32>(std::strtoul(argv[i + 1], nullptr, 10));
  if (!disk::FindCanonicalFilespacePageProfileForSize(S)) {
    std::fprintf(stderr, "usage: --page-size {4096,8192,16384,32768,65536,131072}\n");
    return 2;
  }
  std::printf("PROOF r9_audit_codec page_size=%u\n", S);
  Finding f;
  const u32 expected_slots = (S - 512) / 512;

  // A1.1
  {
    f.Require(pg::AuditChainSlotsPerPage(S) == expected_slots, "slots per page " + std::to_string(pg::AuditChainSlotsPerPage(S)) + " expected " + std::to_string(expected_slots));
    const std::array<std::pair<u32, u32>, 6> table{{{4096, 7}, {8192, 15}, {16384, 31}, {32768, 63}, {65536, 127}, {131072, 255}}};
    for (const auto& [size, slots] : table)
      if (size == S) f.Require(pg::AuditChainSlotsPerPage(S) == slots, "the documented slot count");
    f.Require(pg::AuditChainSlotsPerPage(2048) == 0 && pg::AuditChainSlotsPerPage(512) == 0 && pg::AuditChainSlotsPerPage(0) == 0 &&
                  pg::AuditChainSlotsPerPage(S + 1) == 0,
              "a size that is not a page-size profile has no chain geometry");
    for (const u64 ordinal : {u64{0}, u64{expected_slots - 1}, u64{expected_slots}, u64{3} * expected_slots + 2, u64{1} << 32}) {
      const auto at = pg::LocateAuditSlot(S, ordinal);
      f.Require(at && at->sequence == ordinal / expected_slots && at->slot == ordinal % expected_slots, "LocateAuditSlot " + std::to_string(ordinal));
    }
    f.Require(!pg::LocateAuditSlot(S + 1, 0).has_value(), "LocateAuditSlot refuses a bad size");
  }
  // A1.2
  {
    auto image = FormatPage(S, 5, 0, 0, C::none, &f);
    const auto d = pg::DecodeAuditChainPage(image);
    f.Require(d.ok(), "empty page decodes " + CodeOf(d.error));
    if (d.ok()) {
      const auto& v = *d.view;
      f.Require(v.used == 0 && !v.torn_slot && v.slots == expected_slots && v.next_page == 0 && v.sequence == 0 && v.first_ordinal == 0 &&
                    v.chain_uuid == V7(9) && v.hash_algorithm_id == 1 && v.geometry_id == 1 && v.header.page_type == 0x0518 &&
                    v.header.page_number == 5,
                "empty page family fields");
      f.Require(std::all_of(v.prev_page_root.begin(), v.prev_page_root.end(), [](byte b) { return b == 0; }), "prev root zero");
      for (u32 s = 0; s < v.slots; ++s) {
        const auto slot = pg::DecodeAuditEntry(std::span<const byte>(image).subspan(512 + 512 * s, 512));
        f.Require(slot.status == pg::AuditEntryStatus::empty, "slot empty");
      }
    }
    f.Require(pg::IsAuditChainPageImage(image), "magic present");
    auto seq3 = FormatPage(S, 9, 3, 0, C::none, &f);
    const auto d3 = pg::DecodeAuditChainPage(seq3);
    f.Require(d3.ok() && d3.view->sequence == 3 && d3.view->first_ordinal == 3ull * expected_slots, "sequence 3 first ordinal");
    // refusals of the formatter
    pg::AuditPageFormat bad;
    bad.header = Header(S, 5);
    bad.header.page_type = 0x0301;
    bad.chain_uuid = V7(9);
    std::vector<byte> out(S);
    f.Require(pg::FormatAuditChainPage(bad, out) == C::page_type_invalid, "format refuses another page type");
    bad.header = Header(S, 5);
    bad.chain_uuid = Uuid{};
    f.Require(pg::FormatAuditChainPage(bad, out) == C::chain_uuid_mismatch, "format refuses a nil chain uuid");
    bad.chain_uuid = V7(9);
    bad.next_page = 5;
    f.Require(pg::FormatAuditChainPage(bad, out) == C::link_invalid, "format refuses a self link");
  }
  // A1.3
  {
    pg::AuditHash prev{};
    const std::array<u16, 14> kinds{{1, 2, 3, 4, 5, 6, 16, 17, 18, 19, 20, 21, 22, 23}};
    unsigned tag = 1;
    for (const u16 kind : kinds) {
      auto e = MakeEntry(kind, tag, prev, tag);
      const auto bytes = Encode(e, C::none, &f);
      const auto d = pg::DecodeAuditEntry(bytes);
      f.Require(d.status == pg::AuditEntryStatus::ok && d.entry, "decode kind " + std::to_string(kind));
      if (d.status != pg::AuditEntryStatus::ok) continue;
      const auto& g = *d.entry;
      f.Require(g.kind == e.kind && g.ordinal == e.ordinal && g.entry_uuid == e.entry_uuid && g.event_time_utc_us == e.event_time_utc_us &&
                    g.flags == e.flags && g.outcome == e.outcome && g.transaction_uuid == e.transaction_uuid &&
                    g.transaction_order == e.transaction_order && g.session_uuid == e.session_uuid && g.principal_uuid == e.principal_uuid &&
                    g.agent_type_uuid == e.agent_type_uuid && g.agent_instance_uuid == e.agent_instance_uuid && g.run_uuid == e.run_uuid &&
                    g.subject_a_uuid == e.subject_a_uuid && g.subject_b_uuid == e.subject_b_uuid && g.diagnostic_uuid == e.diagnostic_uuid &&
                    g.policy_uuid == e.policy_uuid && g.policy_generation == e.policy_generation && g.payload == e.payload &&
                    g.prev_entry_hash == e.prev_entry_hash,
                "round trip of kind " + std::to_string(kind));
      const auto independent = IndependentEntryHash(bytes);
      f.Require(std::equal(independent.begin(), independent.end(), bytes.begin() + 416), "entry hash equals the independent recomputation, kind " + std::to_string(kind));
      f.Require(std::equal(independent.begin(), independent.end(), g.entry_hash.begin()), "decoded hash equals the independent one");
      const auto checksum = IndependentChecksum(bytes);
      f.Require(std::equal(checksum.begin(), checksum.end(), bytes.begin() + 504), "checksum equals the independent recomputation");
      const auto digest = Sha(std::vector<byte>(bytes.begin() + 224, bytes.begin() + 352));
      f.Require(std::equal(digest.begin(), digest.end(), bytes.begin() + 352), "payload digest equals the independent one");
      f.Require(std::all_of(bytes.begin() + 448, bytes.begin() + 504, [](byte b) { return b == 0; }), "signature slot zero");
      std::copy(g.entry_hash.begin(), g.entry_hash.end(), prev.begin());
      ++tag;
    }
    auto bad = MakeEntry(7, 0, prev, 1);
    Encode(bad, C::entry_kind_unknown, &f);
    bad = MakeEntry(1, 0, prev, 1);
    bad.signature_alg = 1;
    Encode(bad, C::signature_unsupported, &f);
    f.Require(pg::DecodeAuditEntry(std::vector<byte>(512, 0)).status == pg::AuditEntryStatus::empty, "zero entry is empty");
  }
  // A1.4
  {
    auto image = FormatPage(S, 5, 0, 0, C::none, &f);
    pg::AuditHash prev{};
    u64 ordinal = 0;
    FillPage(image, expected_slots, prev, ordinal, f);
    const auto full = pg::DecodeAuditChainPage(image);
    f.Require(full.ok() && full.view->used == expected_slots, "a full page decodes");
    auto extra = MakeEntry(17, ordinal, prev, 1);
    const auto bytes = Encode(extra);
    const auto refused = pg::AppendAuditEntryBytes(image, ordinal, std::span<const byte, 512>(bytes.data(), 512));
    f.Require(refused.error == C::page_geometry_invalid, "slot S is refused " + CodeOf(refused.error));
    const auto link = pg::SetAuditChainNextPage(image, 6);
    f.Require(link.ok() && link.changed && link.unit_offset == 0, "link written on a full page, unit 0");
    auto second = FormatPage(S, 6, 1, 0, C::none, &f);
    // seal the second page with the first page's root (computed from the decoded entries)
    std::vector<pg::AuditHash> leaves;
    for (u32 s = 0; s < expected_slots; ++s) leaves.push_back(pg::AuditEntryAt(*pg::DecodeAuditChainPage(image).view, s)->entry_hash);
    const auto root = pg::AuditPageRoot(leaves);
    f.Require(root.has_value(), "page root");
    if (root) {
      const auto seal = pg::SealAuditPageHeader(second, *root, leaves.back());
      f.Require(seal.ok() && seal.changed && seal.unit_offset == 0, "seal edits unit 0");
    }
    const auto next = pg::AppendAuditEntryBytes(second, ordinal, std::span<const byte, 512>(bytes.data(), 512));
    f.Require(next.ok() && next.slot == 0 && next.unit_offset == 512, "ordinals continue on the second page, slot 0 at 512");
    const auto d2 = pg::DecodeAuditChainPage(second);
    f.Require(d2.ok() && d2.view->first_ordinal == expected_slots && d2.view->used == 1, "second page first ordinal and used");
    // a link on a page with room is refused; a seal on a non-empty page is refused
    f.Require(pg::SetAuditChainNextPage(second, 7).error == C::link_invalid, "no link on a page with room");
    f.Require(pg::SealAuditPageHeader(second, pg::AuditHash{}, pg::AuditHash{}).error == C::link_invalid, "no seal on a non-empty page");
    // an append with the wrong ordinal is a gap
    const auto gap = pg::AppendAuditEntryBytes(second, ordinal + 5, std::span<const byte, 512>(bytes.data(), 512));
    f.Require(gap.error == C::ordinal_gap, "wrong ordinal is a gap");
  }
  // A1.5
  {
    pg::AuditHash prev{};
    auto e = MakeEntry(18, 3, prev, 11);
    const auto base = Encode(e);
    for (std::size_t at = 0; at < 512; ++at) {
      auto flipped = base;
      flipped[at] ^= 0x01;
      const auto d = pg::DecodeAuditEntry(flipped);
      f.Require(d.status == pg::AuditEntryStatus::error && d.error == C::entry_checksum_invalid, "raw flip of byte " + std::to_string(at) + " refused as checksum, got " + CodeOf(d.error));
    }
    for (std::size_t at = 0; at < 504; ++at) {
      auto flipped = base;
      flipped[at] ^= 0x01;
      Reseal(flipped);
      const auto d = pg::DecodeAuditEntry(flipped);
      std::vector<C> allowed;
      if (at < 4) allowed = {C::entry_magic_invalid};
      else if (at < 6) allowed = {C::page_version_unsupported};
      else if (at < 8) allowed = {C::entry_kind_unknown, C::entry_hash_mismatch};  // a flipped kind may be another known kind
      else if (at == 46 || at == 47 || at >= 450) allowed = {C::entry_reserved_nonzero};
      else if (at == 448 || at == 449) allowed = {C::signature_unsupported};
      else if ((at >= 224 && at < 352) || (at >= 352 && at < 384)) allowed = {C::payload_digest_mismatch};
      else allowed = {C::entry_hash_mismatch};
      const bool ok = d.status == pg::AuditEntryStatus::error && std::find(allowed.begin(), allowed.end(), d.error) != allowed.end();
      f.Require(ok, "re-sealed flip of byte " + std::to_string(at) + " got " + CodeOf(d.error));
    }
    // evict: zero the payload, set bit 2, keep the digest: the chain stays verifiable (same entry hash); without the bit, or with a payload left, it is refused
    {
      auto evicted = base;
      std::fill(evicted.begin() + 224, evicted.begin() + 352, byte{0});
      evicted[40] = static_cast<byte>(evicted[40] | 0x04);
      Reseal(evicted);
      const auto d = pg::DecodeAuditEntry(evicted);
      f.Require(d.status == pg::AuditEntryStatus::ok && d.entry && (d.entry->flags & pg::kAuditFlagPayloadEvicted) != 0, "an evicted entry decodes");
      f.Require(d.entry && std::equal(d.entry->entry_hash.begin(), d.entry->entry_hash.end(), base.begin() + 416), "evicting keeps the entry hash");
      auto no_bit = base;
      std::fill(no_bit.begin() + 224, no_bit.begin() + 352, byte{0});
      Reseal(no_bit);
      f.Require(pg::DecodeAuditEntry(no_bit).error == C::payload_digest_mismatch, "a zeroed payload without the evicted bit is refused");
      auto kept = base;
      kept[40] = static_cast<byte>(kept[40] | 0x04);
      Reseal(kept);
      f.Require(pg::DecodeAuditEntry(kept).error == C::payload_digest_mismatch, "the evicted bit with a payload left is refused");
    }
    // a torn entry (second half zero) is a checksum failure
    auto torn = base;
    std::fill(torn.begin() + 256, torn.end(), byte{0});
    f.Require(pg::DecodeAuditEntry(torn).error == C::entry_checksum_invalid, "torn entry is a checksum failure");
  }
  // A1.6
  {
    const auto good = FormatPage(S, 5, 0);
    const auto expect = [&](std::size_t at, byte value, C code, const char* what) {
      auto image = good;
      image[at] = value;
      f.Require(pg::DecodeAuditChainPage(image).error == code, std::string("header fault ") + what + " got " + CodeOf(pg::DecodeAuditChainPage(image).error));
    };
    expect(128, 'X', C::page_magic_invalid, "magic");
    expect(136, 2, C::page_version_unsupported, "version 2");
    expect(139, 1, C::page_geometry_invalid, "entry bytes");
    expect(140, static_cast<byte>(expected_slots + 1), C::page_geometry_invalid, "slots");
    expect(240, 9, C::algorithm_unsupported, "algorithm 9");
    expect(242, 2, C::page_geometry_invalid, "geometry id");
    expect(244, 1, C::page_geometry_invalid, "reserved family byte");
    expect(264, 1, C::page_geometry_invalid, "reserved link byte");
    auto no_chain = good;
    std::fill(no_chain.begin() + 144, no_chain.begin() + 160, byte{0});
    f.Require(pg::DecodeAuditChainPage(no_chain).error == C::chain_uuid_mismatch, "nil chain uuid");
    auto first_ordinal = good;
    first_ordinal[168] = 1;
    f.Require(pg::DecodeAuditChainPage(first_ordinal).error == C::page_geometry_invalid, "first ordinal disagrees with the sequence");
    auto type = good;
    type[16] ^= 0x01;  // common header: any change breaks the header checksum / type
    f.Require(!pg::DecodeAuditChainPage(type).ok(), "a changed common-header byte is refused");
  }
  // A1.7
  {
    f.Require(512 == pg::kAuditChainEntriesOffset && 256 == pg::kAuditChainLinkOffset, "slot 0 starts at 512, link at 256");
    auto image = FormatPage(S, 5, 0, 0, C::none, &f);
    pg::AuditHash prev{};
    u64 ordinal = 0;
    FillPage(image, 2, prev, ordinal, f);
    // torn slot at every prefix length of the next entry
    auto next = MakeEntry(17, ordinal, prev, 77);
    const auto bytes = Encode(next);
    for (std::size_t prefix = 1; prefix < 512; ++prefix) {
      auto torn = image;
      std::copy_n(bytes.begin(), prefix, torn.begin() + 512 + 512 * 2);
      const auto d = pg::DecodeAuditChainPage(torn);
      f.Require(d.ok() && d.view->used == 2 && d.view->torn_slot && *d.view->torn_slot == 2, "torn tail at prefix " + std::to_string(prefix));
      if (d.ok() && !(d.view->used == 2 && d.view->torn_slot)) break;
    }
    // append over the torn slot succeeds (preimage = torn bytes)
    auto torn = image;
    std::copy_n(bytes.begin(), 100, torn.begin() + 512 + 512 * 2);
    const auto over = pg::AppendAuditEntryBytes(torn, ordinal, std::span<const byte, 512>(bytes.data(), 512));
    f.Require(over.ok() && over.changed && over.slot == 2 &&
                  std::equal(over.preimage.begin(), over.preimage.begin() + 100, bytes.begin()),
              "the next append overwrites the torn slot, preimage = the torn bytes");
    // an append changes exactly one unit
    auto copy = image;
    const auto one = pg::AppendAuditEntryBytes(copy, ordinal, std::span<const byte, 512>(bytes.data(), 512));
    std::size_t changed_units = 0;
    for (std::size_t unit = 0; unit < S / 512; ++unit)
      if (!std::equal(copy.begin() + unit * 512, copy.begin() + unit * 512 + 512, image.begin() + unit * 512)) ++changed_units;
    f.Require(one.ok() && changed_units == 1 && one.unit_offset == 512 + 512 * 2, "an append changes exactly one 512-byte unit");
    // slot after empty
    auto after = image;
    std::copy(bytes.begin(), bytes.end(), after.begin() + 512 + 512 * 4 * (expected_slots > 4 ? 1 : 0));
    if (expected_slots > 4) f.Require(pg::DecodeAuditChainPage(after).error == C::slot_after_empty, "a slot after an empty one: " + CodeOf(pg::DecodeAuditChainPage(after).error));
    // duplicate and gap inside a page
    auto dup = image;
    std::copy_n(image.begin() + 512 + 512, 512, dup.begin() + 512 + 512 * 2);  // entry 1 copied into slot 2
    const auto dd = pg::DecodeAuditChainPage(dup);
    f.Require(dd.error == C::ordinal_duplicate && dd.slot && *dd.slot == 2, "duplicate entry in the next slot: " + CodeOf(dd.error));
    auto gapped = image;
    auto skip = MakeEntry(17, ordinal + 1, prev, 78);
    const auto skipbytes = Encode(skip);
    std::copy(skipbytes.begin(), skipbytes.end(), gapped.begin() + 512 + 512 * 2);
    f.Require(pg::DecodeAuditChainPage(gapped).error == C::ordinal_gap, "an ordinal gap");
    // a link on a page with room
    auto linked = image;
    linked[256] = 5;
    f.Require(pg::DecodeAuditChainPage(linked).error == C::link_invalid, "a link on a page with room");
  }
  // A1.8 the in-code diagnostic registry (durable writers P0): one distinct, well-formed code per cause
  {
    std::set<std::string> seen;
    std::size_t refusals = 0, infos = 0;
    for (std::size_t i = 1; i < pg::kAuditChainCodes.size(); ++i) {
      const auto& row = pg::kAuditChainCodes[i];
      f.Require(static_cast<std::size_t>(row.id) == i, "the registry row " + std::to_string(i) + " is in enum order");
      const std::string code(row.code);
      const bool family = code.rfind("AUDIT.CHAIN.", 0) == 0 || code.rfind("AGENT.EVIDENCE.", 0) == 0 || code.rfind("METRIC.HISTORY.", 0) == 0;
      f.Require(family && code.size() > 15 && code.find(' ') == std::string::npos, "registry code is FAMILY.NAME: " + code);
      f.Require(seen.insert(code).second, "registry code is distinct: " + code);
      (row.information ? infos : refusals)++;
      f.Require(pg::AuditChainCodeString(row.id) == row.code, "AuditChainCodeString returns the row's code: " + code);
    }
    f.Require(refusals == 56 && infos == 5, "the registry holds 56 refusal codes and 5 information classes (" + std::to_string(refusals) + ", " + std::to_string(infos) + ")");
    f.Require(pg::AuditChainCodeString(pg::AuditChainCode::none).empty() && pg::AuditChainCodeString(pg::AuditChainCode::count_).empty(), "none and an out-of-range id have no code");
    f.Require(seen.count("AUDIT.CHAIN.APPEND_BUSY") == 0, "APPEND_BUSY is not registered: the chain has no shared queue");
  }
  std::printf("PROOF_%s r9_audit_codec page_size=%u failures=%d\n", f.failures == 0 ? "GREEN" : "RED", S, f.failures);
  if (f.failures) std::printf("FIRST_FAILING_LINE %s\n", f.first.c_str());
  return f.failures == 0 ? 0 : 1;
}
