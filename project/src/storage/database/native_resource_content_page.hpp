// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_NATIVE_RESOURCE_CONTENT_PAGE (collation in the database, owner 2026-12-15 Q1). The native resource artifact content
// page, page type 0x0014 (PAGE_TYPE_RESOURCE_ARTIFACT_CONTENT, spec RESOURCE-ARTIFACT-NATIVE-CONTENT-PAGE-V1 and
// RESOURCE-ARTIFACT-NATIVE-STORAGE-V1): the common header (SBPGV002) at 0, an SBROW004 row body at 128 and the SHA-256 trailer at
// page_size-32 over the whole image with only the trailer zeroed (the catalog leaf's seal). The body's relation is the artifact
// (relation UUID = artifact UUID); body page/generation equal the header's; next_page_number stays 0. Every row holds exactly two
// direct, non-null canonical BINARY cells: column 1 one unchanged RSAC v1 fragment, column 2 the 80-byte continuation (the next
// page's complete PageRefV2 (48 bytes) then the SHA-256 of that complete successor image (32); 80 zero bytes on the last page).
// Every row of a page repeats the same continuation. Rows are the artifact's fragments in increasing chunk order.
#include "native_common_page_header.hpp"
#include "row_data_page.hpp"
#include "runtime_platform.hpp"
#include <array>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace scratchbird::storage::database {
inline constexpr core::platform::u32 kNativeResourceContentPageType=0x0014;
inline constexpr std::size_t kNativeResourceContinuationBytes=80;
using NativeResourceContinuation=std::array<core::platform::byte,kNativeResourceContinuationBytes>;
// The continuation's fields. A terminal continuation is 80 zero bytes (no reference, no digest).
struct NativeResourceNextPage {
  disk::NativePageReference page;        // complete PageRefV2: filespace, number, generation, page-size profile
  std::array<core::platform::byte,32> sha256{};  // SHA-256 of the complete successor image
};
NativeResourceContinuation EncodeNativeResourceContinuation(const std::optional<NativeResourceNextPage>&) noexcept;
// Nullopt in `next` for the terminal continuation; false for bytes that are neither terminal nor a well-formed reference
// (a zero digest with a reference, a reference with a zero field, nonzero bytes with a zero reference).
bool DecodeNativeResourceContinuation(std::span<const core::platform::byte,kNativeResourceContinuationBytes>,
    std::optional<NativeResourceNextPage>& next) noexcept;
// One row of the page: its identities (owner-issued) and the fragment it carries.
struct NativeResourceContentRow {
  core::platform::Uuid row_uuid,version_uuid;
  std::string_view fragment;  // one RSAC v1 fragment, unchanged
};
struct NativeResourceContentPageInput {
  disk::NativeCommonPageHeader header;   // page type 0x0014
  core::platform::Uuid artifact_uuid;    // the relation
  core::platform::TypedUuid transaction_uuid;
  core::platform::u64 local_transaction_id=0;
  NativeResourceContinuation continuation{};
  std::span<const NativeResourceContentRow> rows;
};
enum class NativeResourceContentPageError {
  none,invalid_header,invalid_body,invalid_integrity,hash_failure,resource_exhausted,row_shape,continuation_mismatch
};
struct NativeResourceContentPageEncodeResult {
  NativeResourceContentPageError error=NativeResourceContentPageError::invalid_body;
  std::vector<core::platform::byte> bytes;
  bool ok() const noexcept{return error==NativeResourceContentPageError::none;}
};
NativeResourceContentPageEncodeResult EncodeNativeResourceContentPage(const NativeResourceContentPageInput&) noexcept;
// The encoded footprint of one row carrying a fragment of `fragment_bytes` (RSAC header + data), and the body capacity of a page:
// a page holds rows while 96 (body header) + the sum of their footprints fits. Nullopt: not computable.
std::optional<core::platform::u64> NativeResourceContentRowFootprint(std::size_t fragment_bytes) noexcept;
core::platform::u64 NativeResourceContentPageCapacity(core::platform::u32 page_size) noexcept;
// A decoded page: header, the relation (artifact) UUID, the rows' identities and fragments (copies), and the one continuation.
struct NativeResourceContentPage {
  disk::NativeCommonPageHeader header;
  core::platform::Uuid artifact_uuid;
  struct Row {core::platform::Uuid row_uuid,version_uuid;core::platform::TypedUuid transaction_uuid;core::platform::u64 local_transaction_id=0;
    std::vector<core::platform::byte> fragment;};
  std::vector<Row> rows;
  NativeResourceContinuation continuation{};
  // The page's full-image SHA-256 (the verified trailer: the whole image with only the trailer zeroed). This is the digest a
  // predecessor's continuation and the artifact row's head_sha256 carry ("the SHA256 of that complete successor image": the page
  // family's full-image digest), so a chain walk hashes each page exactly once.
  std::array<core::platform::byte,32> image_sha256{};
};
struct NativeResourceContentPageDecodeResult {
  NativeResourceContentPageError error=NativeResourceContentPageError::invalid_body;
  std::optional<NativeResourceContentPage> page;
  bool ok() const noexcept{return error==NativeResourceContentPageError::none&&page.has_value();}
};
// Structural decode: header (type 0x0014), the trailer seal, the SBROW004 body (canonical binary cells, zero unused tail), the
// two-cell row shape, the binding of body to header, and one identical continuation on every row. No allocation, owner, MGA or
// chain authority: the caller binds the page to its descriptor, allocation record and predecessor's digest.
NativeResourceContentPageDecodeResult DecodeNativeResourceContentPage(std::span<const core::platform::byte>) noexcept;
}  // namespace scratchbird::storage::database
