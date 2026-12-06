// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "native_common_page_header.hpp"
#include "filespace_page_zero.hpp"
#include "disk_device.hpp"
#include "careful_write.hpp"
#include <array>
#include <optional>
#include <span>
#include <vector>

namespace scratchbird::storage::page {
using scratchbird::core::platform::Uuid;
using scratchbird::core::platform::byte;
using scratchbird::core::platform::u16;
using scratchbird::core::platform::u32;
using scratchbird::core::platform::u64;
struct NativeFilespaceAllocationRoot {
  disk::NativePageReference page;
  Uuid object_uuid;
  std::array<byte,32> sha256{};
  u64 map_generation=0,capacity_generation=0;
  bool operator==(const NativeFilespaceAllocationRoot&) const = default;
};
// SEARCH_KEY: SB_CLARIFY_DIRECTORY_SBFDIR03_IN_PLACE (filespace catalog P2; owner decisions 2026-12-06 Q1/Q2; spec annotation SB_DRIFT_DIRECTORY_SEALED_IMAGE).
// The directory is an IN-PLACE family (SBFDIR03): a page of 256-byte slots, two per 512-byte unit, each slot self-validating (FNV-1a64 over its first 248
// bytes), a free slot all zero, a successor page written first and linked once, no whole-page seal, no digest link, no allocation-root binding. The sealed
// images SBFDIR01/SBFDIR02 are drift and are refused (`sealed_image_unsupported`). The directory record is the AUTHORITY for a member's current role,
// state and capacity floor (the member's own stamp is informational); identity stays exact. Page zero's kind-5 root never moves.
struct NativeFilespaceDirectoryRecord {
  disk::FilespaceBootstrap bootstrap;
  Uuid locator_uuid;  // nil only for the active primary (the file the client opens has no locator row)
  Uuid page_zero_uuid;
  u64 page_zero_generation = 0;
  u64 root_set_generation = 0;
  u64 total_pages = 0;
  u64 verification_epoch = 0;
  std::optional<disk::NativePageReference> operation;
  std::optional<NativeFilespaceAllocationRoot> allocation_root{};  // SBFDIR03 cannot carry it (the sealed binding is drift): an encode with one is refused
  // NEW (P2, SBFDIR03 slot bytes 192..239):
  Uuid creation_request_uuid;      // the add request (idempotency key); nil only for the active primary
  Uuid shadow_of_uuid;             // the shadowed filespace for roles 2 and 15; nil otherwise
  u16 mirror_state = 0;            // 0 none, 1 in_sync, 2 resilvering, 3 behind, 4 broken
  u16 shadow_failure_flags = 0;
  u32 physical_filespace_id = 0;   // the local routing number (0 = the first filespace); not an identity
  u64 state_generation = 1;        // the slot's own edit counter (>= 1; OLD records written before the field existed read as 1)
};
template<class Records> struct NativeFilespaceDirectoryData {
  disk::NativeCommonPageHeader header;
  Uuid object_uuid;
  u64 directory_generation = 0;
  Uuid creator_transaction_uuid;
  u64 creator_local_transaction_id = 0;
  u64 total_records = 0;
  u64 first_record = 0;
  std::optional<disk::NativePageReference> next;
  std::array<byte,32> next_sha256{};
  Records records;
  Uuid creator_operation_uuid{};
};
using NativeFilespaceDirectory=NativeFilespaceDirectoryData<std::vector<NativeFilespaceDirectoryRecord>>;
using NativeFilespaceDirectoryView=NativeFilespaceDirectoryData<std::span<NativeFilespaceDirectoryRecord>>;
using NativeFilespaceDirectoryConstView=NativeFilespaceDirectoryData<std::span<const NativeFilespaceDirectoryRecord>>;
enum class NativeDirectoryError {
  none, invalid_header, invalid_family, invalid_record, invalid_reference,
  invalid_integrity, hash_failure, resource_exhausted, invalid_filespace,
  binding_mismatch, chain_mismatch, io_failure, physical_extent_changed, invalid_backing,
  // NEW (P2, SBFDIR03): one distinct cause each (OLD ended at invalid_backing).
  sealed_image_unsupported,  // the page is a sealed SBFDIR01/SBFDIR02 image (drift; old files are unsupported)
  slot_torn,                 // an occupied-looking slot fails its FNV-1a64 (a torn unit write or a damaged slot: indistinguishable)
  duplicate_filespace,       // two slots (in one page or in the chain) carry one filespace UUID
  duplicate_locator,         // two slots carry one locator UUID
  link_rewrite,              // the successor link is already written and differs
  empty_directory,           // the chain holds no record at all
  slot_occupied,             // an edit would overwrite a slot holding another filespace
  slot_out_of_range,         // a slot index is beyond the page's slots
  slot_free                  // an edit expected an occupied slot (clear/update) and found a free one
};
struct NativeFilespaceDirectoryResult {
  NativeDirectoryError error = NativeDirectoryError::invalid_family;
  std::optional<NativeFilespaceDirectory> directory;
  std::vector<byte> bytes;
  bool ok() const noexcept { return error==NativeDirectoryError::none && directory.has_value(); }
};
// SBFDIR03 geometry (SB_CLARIFY_DIRECTORY_SBFDIR03_IN_PLACE).
inline constexpr std::size_t kNativeDirectorySlotBytes = 256;
inline constexpr std::size_t kNativeDirectoryUnitBytes = 512;     // the write unit: two slots; the family header lies in unit 0
inline constexpr std::size_t kNativeDirectorySlotsOffset = 512;   // slot k at 512 + 256 k
inline constexpr std::size_t kNativeDirectoryFamilyFnvOffset = 376;  // FNV-1a64 over page bytes [128, 376)
// floor((page_size - 512) / 256): 14, 30, 62, 126, 254, 510 for 4096 .. 131072; 0 when the page cannot hold a slot.
constexpr std::size_t NativeDirectorySlotsPerPage(std::size_t page_size) noexcept {
  return page_size > kNativeDirectorySlotsOffset ? (page_size - kNativeDirectorySlotsOffset) / kNativeDirectorySlotBytes : 0;
}
constexpr std::size_t NativeDirectorySlotOffset(std::size_t slot) noexcept { return kNativeDirectorySlotsOffset + kNativeDirectorySlotBytes * slot; }
// FNV-1a 64 (offset basis 14695981039346656037, prime 1099511628211) over a byte range.
u64 NativeDirectoryFnv1a64(std::span<const byte> bytes) noexcept;
// One slot as 256 bytes (records are encoded exactly as stored; validation includes the database binding).
NativeDirectoryError EncodeNativeDirectorySlot(const NativeFilespaceDirectoryRecord&, const Uuid& database_uuid, std::span<byte, kNativeDirectorySlotBytes> out) noexcept;
// Free (all zero) -> *free = true, record untouched; occupied and valid -> record filled; a slot failing its FNV -> slot_torn.
NativeDirectoryError DecodeNativeDirectorySlot(std::span<const byte, kNativeDirectorySlotBytes> in, const Uuid& database_uuid, NativeFilespaceDirectoryRecord& record, bool& free) noexcept;
// In-place edits of a page image held by the caller. Each changes bytes inside exactly ONE 512-byte unit, reports the unit with its preimage, and both the
// old and the new unit are valid. A no-op edit succeeds with changed = false; a refusal leaves the image unchanged.
struct NativeDirectoryEdit {
  NativeDirectoryError error = NativeDirectoryError::invalid_family;
  std::uint32_t unit_offset = 0;
  bool changed = false;
  std::array<byte, kNativeDirectoryUnitBytes> preimage{};
  bool ok() const noexcept { return error == NativeDirectoryError::none; }
};
// Writes `record` into slot `slot` (a free slot, or the slot of the SAME filespace UUID: a state edit).
NativeDirectoryEdit WriteNativeDirectorySlot(std::span<byte> image, std::uint32_t slot, const NativeFilespaceDirectoryRecord& record) noexcept;
// Clears an occupied slot to zero.
NativeDirectoryEdit ClearNativeDirectorySlot(std::span<byte> image, std::uint32_t slot) noexcept;
// Links the successor page: written once (a second, different link is `link_rewrite`; the same link is a no-op).
NativeDirectoryEdit SetNativeDirectoryNext(std::span<byte> image, const disk::NativePageReference& next) noexcept;
// The same edits through a CarefulWriteSink at a page's byte offset: read the 512-byte unit, apply, write the unit back (ONE WriteAt of 512 bytes), Sync.
// `io_ok` false = the sink failed (the unit may be old or new); on a refusal nothing was written.
struct NativeDirectoryUnitWrite {
  NativeDirectoryError error = NativeDirectoryError::invalid_family;
  bool io_ok = true;
  bool changed = false;
  std::uint32_t unit_offset = 0;
  bool ok() const noexcept { return error == NativeDirectoryError::none && io_ok; }
};
NativeDirectoryUnitWrite UpdateNativeDirectorySlot(disk::CarefulWriteSink& sink, u64 page_offset, std::size_t page_size, std::uint32_t slot,
                                                   const NativeFilespaceDirectoryRecord* record, const Uuid& database_uuid) noexcept;
NativeDirectoryUnitWrite LinkNativeDirectoryNext(disk::CarefulWriteSink& sink, u64 page_offset, const disk::NativePageReference& next) noexcept;
NativeFilespaceDirectoryResult EncodeNativeFilespaceDirectory(const NativeFilespaceDirectory&) noexcept;
struct NativeFilespaceDirectoryEncoding {
  NativeDirectoryError error=NativeDirectoryError::invalid_family;
  std::span<const byte> bytes;
  bool ok() const noexcept {return error==NativeDirectoryError::none&&!bytes.empty();}
};
// Descriptor, records, entire output and uniqueness scratch must be disjoint;
// records and UUID scratch must have their normal native alignment.
// One UUID of scratch per record is required; there is no heap fallback.
// Success returns exactly one page in output and leaves its suffix untouched.
// Validation/short-backing refusals leave output unchanged. Scratch may change;
// hash failure may change the page prefix, but never returns usable bytes.
// Caller admits backing before source guards and keeps inputs immutable.
// This constructs an image, not an allocation/publication or durability grant.
NativeFilespaceDirectoryEncoding EncodeNativeFilespaceDirectoryInto(
    const NativeFilespaceDirectoryConstView&,std::span<byte> output,
    std::span<Uuid> uniqueness_scratch) noexcept;
NativeFilespaceDirectoryResult DecodeNativeFilespaceDirectory(const std::vector<byte>&) noexcept;
struct NativeFilespaceDirectoryViewResult {
  NativeDirectoryError error=NativeDirectoryError::invalid_family;
  std::optional<NativeFilespaceDirectoryView> directory;
  bool ok() const noexcept {return error==NativeDirectoryError::none&&directory.has_value();}
};
// Each decoded record also requires one caller-owned UUID for uniqueness
// validation. Scratch is not retained by the view; records must outlive it.
// Input/records/scratch must be disjoint. On refusal no usable view is returned.
NativeFilespaceDirectoryViewResult DecodeNativeFilespaceDirectoryInto(std::span<const byte>,
    std::span<NativeFilespaceDirectoryRecord>,std::span<Uuid> uniqueness_scratch) noexcept;
struct NativeFilespaceDirectoryChainResult {
  NativeDirectoryError error = NativeDirectoryError::invalid_family;
  std::vector<NativeFilespaceDirectoryResult> pages;
  u64 retained_image_bytes = 0;
  bool ok() const noexcept { return error==NativeDirectoryError::none && !pages.empty(); }
};
// Actual supplied owned devices only. Not an attachment, locator lookup,
// checkpoint/MGA grant or completed native publication.
NativeFilespaceDirectoryChainResult ReadNativeFilespaceDirectoryFromOpenDevices(
    const Uuid& database_uuid, const std::vector<disk::NativeFilespaceDevice>&,
    const disk::FilespaceRootReference& head, u64 maximum_retained_image_bytes) noexcept;
struct NativeHistoricalFilespaceImage {
  Uuid filespace_uuid;
  std::vector<byte> page_zero;
};
// Verification inputs only. The owning publication reader must authenticate
// the retained images/root digest; this is not a current directory or capacity
// grant. The ceiling includes supplied page-zero images and bootstrap probes.
NativeFilespaceDirectoryChainResult ReadNativeFilespaceDirectoryAtHistoricalRootFromOpenDevices(
    const Uuid& database_uuid, const std::vector<disk::NativeFilespaceDevice>&,
    const disk::FilespaceRootReference& head, const std::array<byte, 32>& root_sha256,
    const std::vector<NativeHistoricalFilespaceImage>&,
    u64 maximum_retained_image_bytes) noexcept;

struct NativeHistoricalFilespaceImageView {Uuid filespace_uuid;std::span<const byte> page_zero;};
enum class NativeDirectoryChainReadContext { current,historical };
struct NativeDirectoryChainPageView {NativeFilespaceDirectoryView directory;std::span<const byte> image;};
struct NativeDirectoryChainView {
  NativeDirectoryError error=NativeDirectoryError::invalid_reference;
  std::span<const NativeDirectoryChainPageView> pages;
  u64 retained_image_bytes=0;
  std::size_t backing_bytes_used=0;
  bool ok() const noexcept{return error==NativeDirectoryError::none&&!pages.empty();}
};
struct NativeDirectoryChainDeviceRead {
  NativeDirectoryChainView chain;
  core::platform::Status io_status;
  core::platform::DiagnosticRecord io_diagnostic;
  u64 physical_bytes_read=0;
  bool ok() const noexcept{return chain.ok();}
};
// Complete current/historical directory and supplied-member inspection using
// explicit disjoint backing. Batches correspond to supplied device order and
// outlive ALL enclosing source fences. Every returned image/record/descriptor
// remains in backing, not in temporary containers. No current member admission,
// attachment, visibility, permission, allocation or execution authority.
NativeDirectoryChainDeviceRead ReadNativeFilespaceDirectoryChainInto(
    const Uuid&,std::span<const disk::NativeFilespaceDevice>,
    const disk::FilespaceRootReference&,u64 maximum_retained_image_bytes,
    NativeDirectoryChainReadContext,const std::array<byte,32>* root_sha256,
    std::span<const NativeHistoricalFilespaceImageView>,
    std::span<disk::FileDevice::ReadLatencyBatch* const>,std::span<byte> backing) noexcept;

}  // namespace scratchbird::storage::page
