// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "audit_chain_codes.hpp"
#include "audit_chain_hash.hpp"
#include "native_common_page_header.hpp"

#include <array>
#include <optional>
#include <span>

namespace scratchbird::storage::page {

// SEARCH_KEY: SB_AUDIT_CHAIN_PAGE
// Durable writers P1. The audit chain page family "SBAUDC01" under page type 0x0518 (PAGE_TYPE_AUDIT_CHAIN), in the
// session ledger's geometry (512-byte entries, one per write unit, (P - 512) / 512 slots: 7 / 15 / 31 / 63 / 127 / 255 at
// 4096 .. 131072). Layout proposed by the implementation, owner-ratified 2026-12-04 (annotation key
// SB_CLARIFY_AUDIT_CHAIN_PAGE_LAYOUT). Little-endian.
//   0..127    common header (type 0x0518, flags 0)
//   128..255  family header: +128 magic "SBAUDC01" (8), +136 version u16 (1), +138 entry_bytes u16 (512), +140 slots u32,
//             +144 chain_uuid (16), +160 page_sequence u64, +168 first_ordinal u64, +176 prev_page_root (32),
//             +208 prev_page_last_entry_hash (32), +240 hash_algorithm_id u16 (1 = SHA-256), +242 geometry_id u16 (1),
//             +244..255 zero
//   256..511  +256 aligned u64 link to the next page (0 = none); the rest zero
//   512..P-1  512-byte entries; slot i of page s holds ordinal s * slots + i; an empty slot is all zero
// INVARIANT: a page with a successor is FULL (its link is written only after its last slot); the LAST page may be partly
// filled or EMPTY (an empty linked tail page is legal: the next append writes slot 0). A page's prev_page_root and
// prev_page_last_entry_hash (zero on page 0) are written by the SEAL edit before the page is linked, so a linked page is
// always sealed.
// ENTRY (512 bytes, the hashed region is [0,224) and [352,416)):
//   +0 magic "SBAE" | +4 version u16 (1) | +6 kind u16 | +8 ordinal u64 | +16 entry_uuid | +32 event_time_utc_us u64
//   +40 flags u32 (bit0 final_in_txn, bit1 external_audit, bit2 payload_evicted) | +44 outcome u16 | +46 reserved (2, zero)
//   +48 transaction_uuid | +64 transaction_order u64 | +72 session_uuid | +88 principal_uuid | +104 agent_type_uuid
//   +120 agent_instance_uuid | +136 run_uuid | +152 subject_a_uuid | +168 subject_b_uuid | +184 diagnostic_uuid
//   +200 policy_uuid | +216 policy_generation u64 | +224 payload 16 x u64 (128 bytes) | +352 payload_digest (32)
//   +384 prev_entry_hash (32) | +416 entry_hash (32) | +448 signature_alg u16 (0 = none) | +450 signature slot (54, zero)
//   +504 checksum u64 (first 8 bytes of SHA-256 over bytes 0..503)

using scratchbird::core::platform::byte;
using scratchbird::core::platform::u16;
using scratchbird::core::platform::u32;
using scratchbird::core::platform::u64;
using scratchbird::core::platform::Uuid;

inline constexpr std::array<byte, 8> kAuditChainPageMagic{{'S', 'B', 'A', 'U', 'D', 'C', '0', '1'}};
inline constexpr u32 kAuditChainPageType = 0x0518;
inline constexpr u16 kAuditChainPageVersion = 1;
inline constexpr u16 kAuditHashAlgorithmSha256 = 1;
inline constexpr u16 kAuditGeometryV1 = 1;
inline constexpr std::size_t kAuditChainEntriesOffset = 512;
inline constexpr std::size_t kAuditChainLinkOffset = 256;
inline constexpr std::size_t kAuditChainPageSealUnit = 512;  // the header + link unit (page offset 0, 512 bytes)

enum class AuditEntryKind : u16 {
  genesis = 1, commit_seal = 2, session_opened_commitment = 3, session_ended_commitment = 4,
  catalog_commit_commitment = 5, chain_checkpoint = 6,
  agent_run_started = 16, growth_requested = 17, growth_completed = 18, growth_refused = 19, growth_quarantined = 20,
  growth_reconciled = 21, agent_run_ended_no_effect = 22, agent_run_failed = 23,
  // NEW (filespace catalog P4a, SB_FILESPACE_ADD_EVIDENCE): ADD FILESPACE's evidence, written as entries of the ADD's ONE transaction (plan v3 section 4):
  // the request, the outcome (completed / refused / failed; the member UUID in subject_b) and a later orphan reclaim. Append only.
  filespace_add_requested = 24, filespace_add_outcome = 25, filespace_orphan_reclaimed = 26,
};
bool IsKnownAuditEntryKind(u16 kind) noexcept;
inline constexpr u32 kAuditFlagFinalInTxn = 1, kAuditFlagExternalAudit = 2, kAuditFlagPayloadEvicted = 4;

struct AuditEntry {
  u16 kind = 0;
  u64 ordinal = 0;
  Uuid entry_uuid;
  u64 event_time_utc_us = 0;
  u32 flags = 0;
  u16 outcome = 0;
  Uuid transaction_uuid;
  u64 transaction_order = 0;
  Uuid session_uuid, principal_uuid, agent_type_uuid, agent_instance_uuid, run_uuid, subject_a_uuid, subject_b_uuid,
      diagnostic_uuid, policy_uuid;
  u64 policy_generation = 0;
  std::array<u64, 16> payload{};
  AuditHash payload_digest{};   // encode computes it from `payload`; decode returns the stored one (verified)
  AuditHash prev_entry_hash{};  // the caller (chain) sets it
  AuditHash entry_hash{};       // encode computes it; decode returns the stored one (verified)
  u16 signature_alg = 0;        // reserved: 0 in v1
};

// Encodes one entry into 512 bytes: sets the digest, the entry hash and the checksum. `output` untouched on refusal.
AuditChainCode EncodeAuditEntry(const AuditEntry& entry, std::span<byte, kAuditEntryBytes> output) noexcept;
enum class AuditEntryStatus : std::uint8_t { empty, ok, error };
struct AuditEntryDecode {
  AuditEntryStatus status = AuditEntryStatus::error;
  AuditChainCode error = AuditChainCode::entry_checksum_invalid;  // when status == error
  std::optional<AuditEntry> entry;
};
// Check order (documented, tested): all-zero = empty; checksum; magic; version; kind; reserved bytes; signature_alg;
// payload digest; entry hash. A checksum failure is what a torn write looks like (the page decoder treats ONE such slot
// directly after the last complete entry as the ignorable tail).
AuditEntryDecode DecodeAuditEntry(std::span<const byte> bytes) noexcept;

// Slots per page, or 0 when the page size cannot hold a chain page.
u32 AuditChainSlotsPerPage(u32 page_size) noexcept;
struct AuditSlotLocation {
  u64 sequence = 0;
  u32 slot = 0;
};
std::optional<AuditSlotLocation> LocateAuditSlot(u32 page_size, u64 ordinal) noexcept;

struct AuditPageFormat {
  scratchbird::storage::disk::NativeCommonPageHeader header;  // page_type must be 0x0518, flags 0
  Uuid chain_uuid;
  u64 sequence = 0;
  AuditHash prev_page_root{};            // zero for page 0 and for an unsealed spare
  AuditHash prev_page_last_entry_hash{};  // idem
  u64 next_page = 0;
};
AuditChainCode FormatAuditChainPage(const AuditPageFormat& format, std::span<byte> output) noexcept;

struct AuditPageView {
  scratchbird::storage::disk::NativeCommonPageHeader header;
  Uuid chain_uuid;
  u64 sequence = 0, first_ordinal = 0;
  u32 slots = 0;
  AuditHash prev_page_root{}, prev_page_last_entry_hash{};
  u16 hash_algorithm_id = 0, geometry_id = 0;
  u64 next_page = 0;
  u32 used = 0;                  // complete entries, slots 0..used-1
  std::optional<u32> torn_slot;  // the torn slot (== used) when one is present
  std::span<const byte> image;
};
struct AuditPageDecode {
  AuditChainCode error = AuditChainCode::page_geometry_invalid;
  std::optional<AuditPageView> view;
  std::optional<u32> slot;  // the first refused slot
  bool ok() const noexcept { return error == AuditChainCode::none && view.has_value(); }
};
// Structural decode of one page (header, family fields, slots: complete entries bound to their ordinals, then at most one
// torn slot, then zeros). Hash LINKS between entries and pages are the chain walk's business, not the page's.
AuditPageDecode DecodeAuditChainPage(std::span<const byte> image,
                                     const scratchbird::storage::disk::NativeCommonPageHeaderBinding* expected = nullptr) noexcept;
bool IsAuditChainPageImage(std::span<const byte> image) noexcept;
std::optional<AuditEntry> AuditEntryAt(const AuditPageView& view, u32 slot) noexcept;

// One 512-byte unit edit of a page image (the plan's node: new bytes + the preimage the plan checks on disk).
struct AuditPageEdit {
  AuditChainCode error = AuditChainCode::page_geometry_invalid;
  u32 unit_offset = 0;
  bool changed = false;
  std::array<byte, 512> preimage{};
  u32 slot = 0;
  bool ok() const noexcept { return error == AuditChainCode::none; }
};
// Writes the encoded entry (its ordinal must be this page's next ordinal) into the first slot that is not complete.
AuditPageEdit AppendAuditEntryBytes(std::span<byte> image, u64 ordinal, std::span<const byte, kAuditEntryBytes> entry) noexcept;
// Seals the header of a page (sequence > 0, empty, unlinked): prev_page_root + prev_page_last_entry_hash.
AuditPageEdit SealAuditPageHeader(std::span<byte> image, const AuditHash& prev_root, const AuditHash& prev_last_hash) noexcept;
// Links the next page; written once, only on a full page.
AuditPageEdit SetAuditChainNextPage(std::span<byte> image, u64 next_page) noexcept;

}  // namespace scratchbird::storage::page
