// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "audit_chain_page.hpp"

#include "hash_digest_parts.hpp"

#include <algorithm>
#include <limits>

namespace scratchbird::storage::page {
namespace {
namespace disk = scratchbird::storage::disk;
using scratchbird::core::platform::LoadLittle16;
using scratchbird::core::platform::LoadLittle32;
using scratchbird::core::platform::LoadLittle64;
using scratchbird::core::platform::StoreLittle16;
using scratchbird::core::platform::StoreLittle32;
using scratchbird::core::platform::StoreLittle64;
using C = AuditChainCode;

constexpr std::array<byte, 4> kEntryMagic{{'S', 'B', 'A', 'E'}};
constexpr u16 kEntryVersion = 1;
// page family offsets
constexpr std::size_t kMagic = 128, kVersion = 136, kEntryBytesField = 138, kSlotsField = 140, kChain = 144, kSequence = 160,
                      kFirstOrdinal = 168, kPrevRoot = 176, kPrevLast = 208, kAlgorithm = 240, kGeometry = 242,
                      kFamilyEnd = 244, kNextPage = 256, kLinkEnd = 264;
constexpr std::size_t kEntries = kAuditChainEntriesOffset;
constexpr std::size_t kEntry = kAuditEntryBytes;

bool Zero(const byte* data, std::size_t size) {
  return std::all_of(data, data + size, [](byte b) { return b == 0; });
}
std::size_t EntryOffset(u32 slot) { return kEntries + kEntry * slot; }
void PutUuid(byte* at, const Uuid& id) { std::copy(id.bytes.begin(), id.bytes.end(), at); }
Uuid GetUuid(const byte* at) {
  Uuid id;
  std::copy_n(at, 16, id.bytes.begin());
  return id;
}
bool Checksum(std::span<const byte> entry, std::array<byte, 8>& out) {
  const scratchbird::core::hash::HashDigestSegment segment{entry.data(), 504};
  const auto r = scratchbird::core::hash::ComputeSha256DigestPartsNative(&segment, 1);
  if (!r.ok()) return false;
  std::copy_n(r.digest.begin(), 8, out.begin());
  return true;
}

AuditPageEdit Refuse(C error) {
  AuditPageEdit edit;
  edit.error = error;
  return edit;
}
void BeginEdit(std::span<byte> image, std::size_t changed_offset, AuditPageEdit& edit) {
  edit.error = C::none;
  edit.unit_offset = static_cast<u32>(changed_offset - changed_offset % 512);
  std::copy_n(image.data() + edit.unit_offset, 512, edit.preimage.begin());
}
}  // namespace

bool IsKnownAuditEntryKind(u16 kind) noexcept {
  return (kind >= 1 && kind <= 6) || (kind >= 16 && kind <= 26);  // OLD: 16..23; NEW (P4a): + 24..26 (filespace ADD evidence)
}

AuditChainCode EncodeAuditEntry(const AuditEntry& e, std::span<byte, kAuditEntryBytes> out) noexcept {
  if (!IsKnownAuditEntryKind(e.kind)) return C::entry_kind_unknown;
  if (e.signature_alg != 0) return C::signature_unsupported;
  std::array<byte, kEntry> b{};
  std::copy(kEntryMagic.begin(), kEntryMagic.end(), b.begin());
  StoreLittle16(b.data() + 4, kEntryVersion);
  StoreLittle16(b.data() + 6, e.kind);
  StoreLittle64(b.data() + 8, e.ordinal);
  PutUuid(b.data() + 16, e.entry_uuid);
  StoreLittle64(b.data() + 32, e.event_time_utc_us);
  StoreLittle32(b.data() + 40, e.flags);
  StoreLittle16(b.data() + 44, e.outcome);
  PutUuid(b.data() + 48, e.transaction_uuid);
  StoreLittle64(b.data() + 64, e.transaction_order);
  PutUuid(b.data() + 72, e.session_uuid);
  PutUuid(b.data() + 88, e.principal_uuid);
  PutUuid(b.data() + 104, e.agent_type_uuid);
  PutUuid(b.data() + 120, e.agent_instance_uuid);
  PutUuid(b.data() + 136, e.run_uuid);
  PutUuid(b.data() + 152, e.subject_a_uuid);
  PutUuid(b.data() + 168, e.subject_b_uuid);
  PutUuid(b.data() + 184, e.diagnostic_uuid);
  PutUuid(b.data() + 200, e.policy_uuid);
  StoreLittle64(b.data() + 216, e.policy_generation);
  for (std::size_t i = 0; i < 16; ++i) StoreLittle64(b.data() + 224 + 8 * i, e.payload[i]);
  const auto digest = AuditPayloadDigest(b);
  if (!digest) return C::append_io_failed;
  std::copy(digest->begin(), digest->end(), b.begin() + 352);
  std::copy(e.prev_entry_hash.begin(), e.prev_entry_hash.end(), b.begin() + 384);
  const auto hash = AuditEntryHash(b);
  if (!hash) return C::append_io_failed;
  std::copy(hash->begin(), hash->end(), b.begin() + 416);
  std::array<byte, 8> checksum;
  if (!Checksum(b, checksum)) return C::append_io_failed;
  std::copy(checksum.begin(), checksum.end(), b.begin() + 504);
  std::copy(b.begin(), b.end(), out.begin());
  return C::none;
}

AuditEntryDecode DecodeAuditEntry(std::span<const byte> bytes) noexcept {
  AuditEntryDecode r;
  const auto fail = [&](C error) {
    r.status = AuditEntryStatus::error;
    r.error = error;
    return r;
  };
  if (bytes.size() != kEntry) return fail(C::page_geometry_invalid);
  if (Zero(bytes.data(), kEntry)) {
    r.status = AuditEntryStatus::empty;
    r.error = C::none;
    return r;
  }
  std::array<byte, 8> checksum;
  if (!Checksum(bytes, checksum)) return fail(C::append_io_failed);
  if (!std::equal(checksum.begin(), checksum.end(), bytes.begin() + 504)) return fail(C::entry_checksum_invalid);
  const byte* p = bytes.data();
  if (!std::equal(kEntryMagic.begin(), kEntryMagic.end(), p)) return fail(C::entry_magic_invalid);
  if (LoadLittle16(p + 4) != kEntryVersion) return fail(C::page_version_unsupported);
  if (!IsKnownAuditEntryKind(LoadLittle16(p + 6))) return fail(C::entry_kind_unknown);
  if (!Zero(p + 46, 2) || !Zero(p + 450, 54)) return fail(C::entry_reserved_nonzero);
  if (LoadLittle16(p + 448) != 0) return fail(C::signature_unsupported);
  const auto digest = AuditPayloadDigest(bytes);
  if (!digest) return fail(C::append_io_failed);
  const bool evicted = (LoadLittle32(p + 40) & kAuditFlagPayloadEvicted) != 0;
  if (evicted) {
    // An evicted payload is zero and its digest stays (the hash does not cover the payload bytes nor the evicted flag): position and link survive.
    if (!Zero(p + 224, 128)) return fail(C::payload_digest_mismatch);
  } else if (!std::equal(digest->begin(), digest->end(), p + 352)) {
    return fail(C::payload_digest_mismatch);
  }
  const auto hash = AuditEntryHash(bytes);
  if (!hash) return fail(C::append_io_failed);
  if (!std::equal(hash->begin(), hash->end(), p + 416)) return fail(C::entry_hash_mismatch);
  AuditEntry e;
  e.kind = LoadLittle16(p + 6);
  e.ordinal = LoadLittle64(p + 8);
  e.entry_uuid = GetUuid(p + 16);
  e.event_time_utc_us = LoadLittle64(p + 32);
  e.flags = LoadLittle32(p + 40);
  e.outcome = LoadLittle16(p + 44);
  e.transaction_uuid = GetUuid(p + 48);
  e.transaction_order = LoadLittle64(p + 64);
  e.session_uuid = GetUuid(p + 72);
  e.principal_uuid = GetUuid(p + 88);
  e.agent_type_uuid = GetUuid(p + 104);
  e.agent_instance_uuid = GetUuid(p + 120);
  e.run_uuid = GetUuid(p + 136);
  e.subject_a_uuid = GetUuid(p + 152);
  e.subject_b_uuid = GetUuid(p + 168);
  e.diagnostic_uuid = GetUuid(p + 184);
  e.policy_uuid = GetUuid(p + 200);
  e.policy_generation = LoadLittle64(p + 216);
  for (std::size_t i = 0; i < 16; ++i) e.payload[i] = LoadLittle64(p + 224 + 8 * i);
  std::copy_n(p + 352, 32, e.payload_digest.begin());
  std::copy_n(p + 384, 32, e.prev_entry_hash.begin());
  std::copy_n(p + 416, 32, e.entry_hash.begin());
  r.status = AuditEntryStatus::ok;
  r.error = C::none;
  r.entry = e;
  return r;
}

u32 AuditChainSlotsPerPage(u32 page_size) noexcept {
  if (page_size <= kEntries || page_size % 512 || !disk::FindCanonicalFilespacePageProfileForSize(page_size)) return 0;
  return (page_size - static_cast<u32>(kEntries)) / static_cast<u32>(kEntry);
}

std::optional<AuditSlotLocation> LocateAuditSlot(u32 page_size, u64 ordinal) noexcept {
  const u32 slots = AuditChainSlotsPerPage(page_size);
  if (!slots) return std::nullopt;
  return AuditSlotLocation{ordinal / slots, static_cast<u32>(ordinal % slots)};
}

AuditChainCode FormatAuditChainPage(const AuditPageFormat& f, std::span<byte> output) noexcept {
  const u32 page_size = f.header.page_size_bytes;
  const u32 slots = AuditChainSlotsPerPage(page_size);
  if (!slots) return C::page_geometry_invalid;
  if (f.header.page_type != kAuditChainPageType || f.header.flags) return C::page_type_invalid;
  if (f.chain_uuid.is_nil()) return C::chain_uuid_mismatch;
  const auto header = disk::EncodeNativeCommonPageHeader(f.header);
  if (!header.ok()) return C::page_type_invalid;
  if (f.sequence > std::numeric_limits<u64>::max() / slots) return C::page_geometry_invalid;
  if (f.next_page == f.header.page_number) return C::link_invalid;
  if (output.size() < page_size) return C::page_geometry_invalid;
  auto page = output.first(page_size);
  std::fill(page.begin(), page.end(), byte{0});
  byte* p = page.data();
  std::copy(header.bytes->begin(), header.bytes->end(), p);
  std::copy(kAuditChainPageMagic.begin(), kAuditChainPageMagic.end(), p + kMagic);
  StoreLittle16(p + kVersion, kAuditChainPageVersion);
  StoreLittle16(p + kEntryBytesField, static_cast<u16>(kEntry));
  StoreLittle32(p + kSlotsField, slots);
  PutUuid(p + kChain, f.chain_uuid);
  StoreLittle64(p + kSequence, f.sequence);
  StoreLittle64(p + kFirstOrdinal, f.sequence * slots);
  std::copy(f.prev_page_root.begin(), f.prev_page_root.end(), p + kPrevRoot);
  std::copy(f.prev_page_last_entry_hash.begin(), f.prev_page_last_entry_hash.end(), p + kPrevLast);
  StoreLittle16(p + kAlgorithm, kAuditHashAlgorithmSha256);
  StoreLittle16(p + kGeometry, kAuditGeometryV1);
  StoreLittle64(p + kNextPage, f.next_page);
  return C::none;
}

bool IsAuditChainPageImage(std::span<const byte> image) noexcept {
  return image.size() >= kMagic + kAuditChainPageMagic.size() &&
         std::equal(kAuditChainPageMagic.begin(), kAuditChainPageMagic.end(), image.data() + kMagic);
}

AuditPageDecode DecodeAuditChainPage(std::span<const byte> image, const disk::NativeCommonPageHeaderBinding* expected) noexcept {
  AuditPageDecode r;
  if (image.size() < disk::kNativeCommonPageHeaderBytes) return r;
  const auto header = disk::DecodeNativeCommonPageHeader(image.data(), disk::kNativeCommonPageHeaderBytes, expected);
  if (!header.ok() || header.header->page_type != kAuditChainPageType || header.header->flags) {
    r.error = C::page_type_invalid;
    return r;
  }
  const u32 slots = AuditChainSlotsPerPage(header.header->page_size_bytes);
  if (!slots || image.size() != header.header->page_size_bytes) {
    r.error = C::page_geometry_invalid;
    return r;
  }
  const byte* p = image.data();
  if (!IsAuditChainPageImage(image)) {
    r.error = C::page_magic_invalid;
    return r;
  }
  if (LoadLittle16(p + kVersion) != kAuditChainPageVersion) {
    r.error = C::page_version_unsupported;
    return r;
  }
  if (LoadLittle16(p + kAlgorithm) != kAuditHashAlgorithmSha256) {
    r.error = C::algorithm_unsupported;
    return r;
  }
  if (LoadLittle16(p + kEntryBytesField) != kEntry || LoadLittle32(p + kSlotsField) != slots ||
      LoadLittle16(p + kGeometry) != kAuditGeometryV1 || !Zero(p + kFamilyEnd, kNextPage - kFamilyEnd) ||
      !Zero(p + kLinkEnd, kEntries - kLinkEnd)) {
    r.error = C::page_geometry_invalid;
    return r;
  }
  AuditPageView v;
  v.header = *header.header;
  v.chain_uuid = GetUuid(p + kChain);
  v.sequence = LoadLittle64(p + kSequence);
  v.first_ordinal = LoadLittle64(p + kFirstOrdinal);
  if (v.chain_uuid.is_nil()) {
    r.error = C::chain_uuid_mismatch;
    return r;
  }
  if (v.sequence > std::numeric_limits<u64>::max() / slots || v.first_ordinal != v.sequence * slots) {
    r.error = C::page_geometry_invalid;
    return r;
  }
  v.slots = slots;
  std::copy_n(p + kPrevRoot, 32, v.prev_page_root.begin());
  std::copy_n(p + kPrevLast, 32, v.prev_page_last_entry_hash.begin());
  v.hash_algorithm_id = LoadLittle16(p + kAlgorithm);
  v.geometry_id = LoadLittle16(p + kGeometry);
  v.next_page = LoadLittle64(p + kNextPage);
  v.image = image;
  if (v.next_page == v.header.page_number) {
    r.error = C::link_invalid;
    return r;
  }
  u32 slot = 0;
  for (; slot < slots; ++slot) {
    const auto bytes = image.subspan(EntryOffset(slot), kEntry);
    const auto d = DecodeAuditEntry(bytes);
    if (d.status == AuditEntryStatus::empty) break;
    if (d.status == AuditEntryStatus::ok) {
      const u64 expected_ordinal = v.first_ordinal + slot;
      if (d.entry->ordinal != expected_ordinal) {
        r.error = (slot > 0 || v.first_ordinal > 0) && d.entry->ordinal + 1 == expected_ordinal ? C::ordinal_duplicate
                                                                                                : C::ordinal_gap;
        r.slot = slot;
        return r;
      }
      continue;
    }
    if (d.error != C::entry_checksum_invalid) {
      r.error = d.error;
      r.slot = slot;
      return r;
    }
    v.torn_slot = slot;  // the one torn slot a crash can leave
    break;
  }
  v.used = slot;
  for (u32 later = v.torn_slot ? slot + 1 : slot; later < slots; ++later) {
    if (!Zero(image.data() + EntryOffset(later), kEntry)) {
      // A checksum-invalid slot with entries AFTER it is not a torn tail (a crash leaves nothing after the torn slot): the entry is corrupted.
      r.error = v.torn_slot ? C::entry_checksum_invalid : C::slot_after_empty;
      r.slot = v.torn_slot ? *v.torn_slot : later;
      return r;
    }
  }
  if (v.next_page != 0 && v.used != v.slots) {
    r.error = C::link_invalid;
    r.slot = v.used;
    return r;
  }
  r.error = C::none;
  r.view = v;
  return r;
}

std::optional<AuditEntry> AuditEntryAt(const AuditPageView& view, u32 slot) noexcept {
  if (slot >= view.used || view.image.size() < EntryOffset(slot) + kEntry) return std::nullopt;
  const auto d = DecodeAuditEntry(view.image.subspan(EntryOffset(slot), kEntry));
  if (d.status != AuditEntryStatus::ok) return std::nullopt;
  return d.entry;
}

AuditPageEdit AppendAuditEntryBytes(std::span<byte> image, u64 ordinal, std::span<const byte, kAuditEntryBytes> entry) noexcept {
  const auto decoded = DecodeAuditChainPage(image);
  if (!decoded.ok()) return Refuse(decoded.error == C::none ? C::page_geometry_invalid : decoded.error);
  const auto& view = *decoded.view;
  if (view.used >= view.slots || view.next_page != 0) return Refuse(C::page_geometry_invalid);  // full: grow first
  if (ordinal != view.first_ordinal + view.used) return Refuse(C::ordinal_gap);
  const std::size_t at = EntryOffset(view.used);
  AuditPageEdit edit;
  BeginEdit(image, at, edit);
  edit.slot = view.used;
  std::copy(entry.begin(), entry.end(), image.data() + at);
  edit.changed = true;
  return edit;
}

AuditPageEdit SealAuditPageHeader(std::span<byte> image, const AuditHash& prev_root, const AuditHash& prev_last_hash) noexcept {
  const auto decoded = DecodeAuditChainPage(image);
  if (!decoded.ok()) return Refuse(decoded.error == C::none ? C::page_geometry_invalid : decoded.error);
  const auto& view = *decoded.view;
  if (view.sequence == 0 || view.used != 0 || view.next_page != 0 || view.torn_slot) return Refuse(C::link_invalid);
  AuditPageEdit edit;
  BeginEdit(image, kPrevRoot, edit);
  const bool same = std::equal(prev_root.begin(), prev_root.end(), image.data() + kPrevRoot) &&
                    std::equal(prev_last_hash.begin(), prev_last_hash.end(), image.data() + kPrevLast);
  if (!same) {
    std::copy(prev_root.begin(), prev_root.end(), image.data() + kPrevRoot);
    std::copy(prev_last_hash.begin(), prev_last_hash.end(), image.data() + kPrevLast);
    edit.changed = true;
  }
  return edit;
}

AuditPageEdit SetAuditChainNextPage(std::span<byte> image, u64 next_page) noexcept {
  const auto decoded = DecodeAuditChainPage(image);
  if (!decoded.ok()) return Refuse(decoded.error == C::none ? C::page_geometry_invalid : decoded.error);
  const auto& view = *decoded.view;
  const u64 current = view.next_page;
  if (next_page == 0 || next_page == view.header.page_number) return Refuse(C::link_invalid);
  if (current != 0 && current != next_page) return Refuse(C::link_invalid);
  if (current == 0 && (view.used != view.slots || view.torn_slot)) return Refuse(C::link_invalid);
  AuditPageEdit edit;
  BeginEdit(image, kNextPage, edit);
  if (current != next_page) {
    StoreLittle64(image.data() + kNextPage, next_page);
    edit.changed = true;
  }
  return edit;
}

}  // namespace scratchbird::storage::page
