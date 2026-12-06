// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "catalog_record_codec.hpp"
#include "catalog_value_codec.hpp"
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace scratchbird::core::catalog {
// SEARCH_KEY: SB_CATALOG_FILESPACE_LOCATOR (filespace catalog P1; owner decisions 2026-12-06; spec annotation SB_CLARIFY_FILESPACE_LOCATOR).
// A member's locator is its OWN catalog row: record kind `filespace`, subtype `filespace_locator` (63), payload schema 65703 version 1. The locator
// bytes are DATA (a path or a device node name as opaque octets, never an identifier, no encoding assumption, no NUL); the row's identity is the
// locator UUID the directory slot carries. The first filespace (the file the client opens) has NO locator row and a nil locator UUID in its slot.
// A move is a successor version of this row (generation + 1); the directory is untouched. Resolution of the bytes to a path, and the policy that
// restricts it, are the add/attach operations' business (later phases); this is the codec and the row's own binding rules only.
enum class CatalogFilespaceLocatorKind : u16 { relative_to_root_directory = 1, absolute_path = 2, block_device = 3 };  // 4 (URI) is reserved and refused
// MEASURED, not chosen (proof_r3_locator_fit, filespace catalog P1): the production leaf encoder holds a locator row ALONE with at most 3048 locator bytes in a 4096-byte page
// (4096 is the smallest, tentative profile; 8192 and above hold 4096 and more). A catalog row does not span pages in this writer (owner Q145 asks that rows span pages in
// general: when they do, this bound can rise to the 4096 of PATH_MAX). 3000 keeps 48 bytes of margin below the measured capacity.
inline constexpr std::size_t kCatalogFilespaceLocatorMaximumBytes = 3000;
inline constexpr std::size_t kCatalogFilespaceLocatorEncodedMaximum = 24 + 6 * 8 + 16 + 16 + 8 + kCatalogFilespaceLocatorMaximumBytes + 8 + 8;
struct CatalogFilespaceLocator {
  Uuid locator_uuid;
  Uuid filespace_uuid;
  u16 locator_kind = 0;
  std::vector<byte> locator_bytes;
  u64 locator_generation = 0;
  u64 creator_transaction_number = 0;
};
// One distinct cause per refusal.
enum class CatalogFilespaceLocatorCause : u8 {
  none, framing, identity_invalid, identities_equal, kind_reserved_uri, kind_unregistered, bytes_empty, bytes_too_long, bytes_contain_nul,
  generation_zero, transaction_zero, value_block
};
constexpr const char* CatalogFilespaceLocatorCauseName(CatalogFilespaceLocatorCause c) noexcept {
  switch (c) {
    case CatalogFilespaceLocatorCause::none: return "none";
    case CatalogFilespaceLocatorCause::framing: return "framing";
    case CatalogFilespaceLocatorCause::identity_invalid: return "identity_invalid";
    case CatalogFilespaceLocatorCause::identities_equal: return "identities_equal";
    case CatalogFilespaceLocatorCause::kind_reserved_uri: return "kind_reserved_uri";
    case CatalogFilespaceLocatorCause::kind_unregistered: return "kind_unregistered";
    case CatalogFilespaceLocatorCause::bytes_empty: return "bytes_empty";
    case CatalogFilespaceLocatorCause::bytes_too_long: return "bytes_too_long";
    case CatalogFilespaceLocatorCause::bytes_contain_nul: return "bytes_contain_nul";
    case CatalogFilespaceLocatorCause::generation_zero: return "generation_zero";
    case CatalogFilespaceLocatorCause::transaction_zero: return "transaction_zero";
    case CatalogFilespaceLocatorCause::value_block: return "value_block";
  }
  return "unknown";
}
// NEW (P2): the heap-free read of a locator payload: identities and numbers by value, the locator bytes as a view INTO the input (it must outlive the view).
// The open-time verifier uses it (it allocates nothing); the owning decode below is built on it.
struct CatalogFilespaceLocatorView {
  Uuid locator_uuid;
  Uuid filespace_uuid;
  u16 locator_kind = 0;
  std::span<const byte> locator_bytes;
  u64 locator_generation = 0;
  u64 creator_transaction_number = 0;
};
struct CatalogFilespaceLocatorViewResult {
  CatalogValueError error = CatalogValueError::invalid_value;
  CatalogFilespaceLocatorCause cause = CatalogFilespaceLocatorCause::framing;
  std::optional<CatalogFilespaceLocatorView> record;
  bool ok() const noexcept { return error == CatalogValueError::none && record.has_value(); }
};
CatalogFilespaceLocatorViewResult DecodeCatalogFilespaceLocatorView(std::string_view) noexcept;
struct CatalogFilespaceLocatorResult {
  CatalogValueError error = CatalogValueError::invalid_value;
  CatalogFilespaceLocatorCause cause = CatalogFilespaceLocatorCause::framing;
  std::optional<CatalogFilespaceLocator> record;
  bool ok() const noexcept { return error == CatalogValueError::none && record.has_value(); }
};
CatalogFilespaceLocatorCause ValidateCatalogFilespaceLocator(const CatalogFilespaceLocator&) noexcept;
std::optional<std::size_t> CatalogFilespaceLocatorEncodedBytes(const CatalogFilespaceLocator&);
CatalogValueEncodeIntoResult EncodeCatalogFilespaceLocatorInto(const CatalogFilespaceLocator&, std::span<byte> backing);
CatalogValueEncodeResult EncodeCatalogFilespaceLocator(const CatalogFilespaceLocator&);
CatalogFilespaceLocatorResult DecodeCatalogFilespaceLocator(std::string_view);
bool IsCatalogFilespaceLocatorPayload(std::string_view);
// Row binding: kind filespace, subtype filespace_locator, object identity = the locator UUID, no owning schema.
bool CatalogFilespaceLocatorMatchesHeader(const CatalogTypedRecordView&);
bool CatalogFilespaceLocatorMatchesMetadata(const CatalogMetadataVersionView&);
}  // namespace scratchbird::core::catalog
