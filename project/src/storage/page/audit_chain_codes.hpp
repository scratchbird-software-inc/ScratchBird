// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace scratchbird::storage::page {

// SEARCH_KEY: SB_AUDIT_CHAIN_CODES
// The in-code registry of the audit chain's diagnostic codes (durable writers P0, owner 2026-12-04): one distinct
// code per cause, string literals "FAMILY.NAME" (the GrowthErrorCode / DATABASE.OPEN_* convention: an enum, a Code()
// switch-equivalent table, and a distinctness check in the owning proof). Errors are message vectors the parser
// renders; the engine renders no text. The central spec CSV is NOT edited here (owner/spec-authority edit).
//
// REFUSALS (a request or a file is refused) and INFORMATION classes (a finding that is reported, never refused).
// APPEND_BUSY of the first design is NOT registered: the chain has no shared queue (design-writer-threading.md 6).
enum class AuditChainCode : std::uint16_t {
  none = 0,
  // ---- page / entry codec
  page_magic_invalid, page_version_unsupported, page_geometry_invalid, page_type_invalid, algorithm_unsupported,
  entry_checksum_invalid, entry_hash_mismatch, entry_kind_unknown, entry_magic_invalid, entry_reserved_nonzero,
  payload_digest_mismatch, signature_unsupported,
  // ---- chain structure (verifier / open walk)
  prev_hash_mismatch, ordinal_gap, ordinal_duplicate, slot_after_empty, page_root_mismatch, page_last_hash_mismatch,
  link_invalid, chain_uuid_mismatch, page_unreached, chain_too_long, genesis_missing, genesis_invalid,
  // ---- anchor
  anchor_missing, anchor_invalid, anchor_genesis_mismatch, anchor_page_mismatch, anchor_duplicate,
  // ---- transaction binding / seals
  seal_missing, seal_mismatch, txn_unresolved,
  // ---- read
  read_io_failed,
  // ---- append (writer)
  append_no_space, append_io_failed, append_denied, append_invalid_request, failed_closed,
  // ---- surface
  read_denied, verify_denied, export_denied,
  // ---- agent evidence
  evidence_requested_not_committed, evidence_before_effect_refused, evidence_after_effect_failed,
  evidence_principal_mismatch, evidence_append_denied,
  // ---- metric history (P5 uses them; registered with the family)
  metric_page_magic_invalid, metric_batch_checksum_invalid, metric_sample_too_large_for_page, metric_sequence_gap,
  metric_no_space_reserve_protected, metric_writer_txn_invalid, metric_series_unknown, metric_descriptor_stale,
  metric_write_denied, metric_stack_overwrite,
  // ---- information classes (not refusals)
  info_torn_tail_ignored, info_payload_evicted, info_orphan_page, info_requested_no_outcome, info_entry_txn_rolled_back,
  count_
};

struct AuditChainCodeRow {
  AuditChainCode id;
  std::string_view code;
  bool information;
};

inline constexpr std::array<AuditChainCodeRow, static_cast<std::size_t>(AuditChainCode::count_)> kAuditChainCodes{{
    {AuditChainCode::none, "", false},
    {AuditChainCode::page_magic_invalid, "AUDIT.CHAIN.PAGE_MAGIC_INVALID", false},
    {AuditChainCode::page_version_unsupported, "AUDIT.CHAIN.PAGE_VERSION_UNSUPPORTED", false},
    {AuditChainCode::page_geometry_invalid, "AUDIT.CHAIN.PAGE_GEOMETRY_INVALID", false},
    {AuditChainCode::page_type_invalid, "AUDIT.CHAIN.PAGE_TYPE_INVALID", false},
    {AuditChainCode::algorithm_unsupported, "AUDIT.CHAIN.ALGORITHM_UNSUPPORTED", false},
    {AuditChainCode::entry_checksum_invalid, "AUDIT.CHAIN.ENTRY_CHECKSUM_INVALID", false},
    {AuditChainCode::entry_hash_mismatch, "AUDIT.CHAIN.ENTRY_HASH_MISMATCH", false},
    {AuditChainCode::entry_kind_unknown, "AUDIT.CHAIN.ENTRY_KIND_UNKNOWN", false},
    {AuditChainCode::entry_magic_invalid, "AUDIT.CHAIN.ENTRY_MAGIC_INVALID", false},
    {AuditChainCode::entry_reserved_nonzero, "AUDIT.CHAIN.ENTRY_RESERVED_NONZERO", false},
    {AuditChainCode::payload_digest_mismatch, "AUDIT.CHAIN.PAYLOAD_DIGEST_MISMATCH", false},
    {AuditChainCode::signature_unsupported, "AUDIT.CHAIN.SIGNATURE_UNSUPPORTED", false},
    {AuditChainCode::prev_hash_mismatch, "AUDIT.CHAIN.PREV_HASH_MISMATCH", false},
    {AuditChainCode::ordinal_gap, "AUDIT.CHAIN.ORDINAL_GAP", false},
    {AuditChainCode::ordinal_duplicate, "AUDIT.CHAIN.ORDINAL_DUPLICATE", false},
    {AuditChainCode::slot_after_empty, "AUDIT.CHAIN.SLOT_AFTER_EMPTY", false},
    {AuditChainCode::page_root_mismatch, "AUDIT.CHAIN.PAGE_ROOT_MISMATCH", false},
    {AuditChainCode::page_last_hash_mismatch, "AUDIT.CHAIN.PAGE_LAST_HASH_MISMATCH", false},
    {AuditChainCode::link_invalid, "AUDIT.CHAIN.LINK_INVALID", false},
    {AuditChainCode::chain_uuid_mismatch, "AUDIT.CHAIN.CHAIN_UUID_MISMATCH", false},
    {AuditChainCode::page_unreached, "AUDIT.CHAIN.PAGE_UNREACHED", false},
    {AuditChainCode::chain_too_long, "AUDIT.CHAIN.CHAIN_TOO_LONG", false},
    {AuditChainCode::genesis_missing, "AUDIT.CHAIN.GENESIS_MISSING", false},
    {AuditChainCode::genesis_invalid, "AUDIT.CHAIN.GENESIS_INVALID", false},
    {AuditChainCode::anchor_missing, "AUDIT.CHAIN.ANCHOR_MISSING", false},
    {AuditChainCode::anchor_invalid, "AUDIT.CHAIN.ANCHOR_INVALID", false},
    {AuditChainCode::anchor_genesis_mismatch, "AUDIT.CHAIN.ANCHOR_GENESIS_MISMATCH", false},
    {AuditChainCode::anchor_page_mismatch, "AUDIT.CHAIN.ANCHOR_PAGE_MISMATCH", false},
    {AuditChainCode::anchor_duplicate, "AUDIT.CHAIN.ANCHOR_DUPLICATE", false},
    {AuditChainCode::seal_missing, "AUDIT.CHAIN.SEAL_MISSING", false},
    {AuditChainCode::seal_mismatch, "AUDIT.CHAIN.SEAL_MISMATCH", false},
    {AuditChainCode::txn_unresolved, "AUDIT.CHAIN.TXN_UNRESOLVED", false},
    {AuditChainCode::read_io_failed, "AUDIT.CHAIN.READ_IO_FAILED", false},
    {AuditChainCode::append_no_space, "AUDIT.CHAIN.APPEND_NO_SPACE", false},
    {AuditChainCode::append_io_failed, "AUDIT.CHAIN.APPEND_IO_FAILED", false},
    {AuditChainCode::append_denied, "AUDIT.CHAIN.APPEND_DENIED", false},
    {AuditChainCode::append_invalid_request, "AUDIT.CHAIN.APPEND_INVALID_REQUEST", false},
    {AuditChainCode::failed_closed, "AUDIT.CHAIN.FAILED_CLOSED", false},
    {AuditChainCode::read_denied, "AUDIT.CHAIN.READ_DENIED", false},
    {AuditChainCode::verify_denied, "AUDIT.CHAIN.VERIFY_DENIED", false},
    {AuditChainCode::export_denied, "AUDIT.CHAIN.EXPORT_DENIED", false},
    {AuditChainCode::evidence_requested_not_committed, "AGENT.EVIDENCE.REQUESTED_NOT_COMMITTED", false},
    {AuditChainCode::evidence_before_effect_refused, "AGENT.EVIDENCE.BEFORE_EFFECT_REFUSED", false},
    {AuditChainCode::evidence_after_effect_failed, "AGENT.EVIDENCE.AFTER_EFFECT_FAILED", false},
    {AuditChainCode::evidence_principal_mismatch, "AGENT.EVIDENCE.PRINCIPAL_MISMATCH", false},
    {AuditChainCode::evidence_append_denied, "AGENT.EVIDENCE.APPEND_DENIED", false},
    {AuditChainCode::metric_page_magic_invalid, "METRIC.HISTORY.PAGE_MAGIC_INVALID", false},
    {AuditChainCode::metric_batch_checksum_invalid, "METRIC.HISTORY.BATCH_CHECKSUM_INVALID", false},
    {AuditChainCode::metric_sample_too_large_for_page, "METRIC.HISTORY.SAMPLE_TOO_LARGE_FOR_PAGE", false},
    {AuditChainCode::metric_sequence_gap, "METRIC.HISTORY.SEQUENCE_GAP", false},
    {AuditChainCode::metric_no_space_reserve_protected, "METRIC.HISTORY.NO_SPACE_RESERVE_PROTECTED", false},
    {AuditChainCode::metric_writer_txn_invalid, "METRIC.HISTORY.WRITER_TXN_INVALID", false},
    {AuditChainCode::metric_series_unknown, "METRIC.HISTORY.SERIES_UNKNOWN", false},
    {AuditChainCode::metric_descriptor_stale, "METRIC.HISTORY.DESCRIPTOR_STALE", false},
    {AuditChainCode::metric_write_denied, "METRIC.HISTORY.WRITE_DENIED", false},
    {AuditChainCode::metric_stack_overwrite, "METRIC.HISTORY.STACK_OVERWRITE", false},
    {AuditChainCode::info_torn_tail_ignored, "AUDIT.CHAIN.TORN_TAIL_IGNORED", true},
    {AuditChainCode::info_payload_evicted, "AUDIT.CHAIN.PAYLOAD_EVICTED", true},
    {AuditChainCode::info_orphan_page, "AUDIT.CHAIN.ORPHAN_PAGE", true},
    {AuditChainCode::info_requested_no_outcome, "AUDIT.CHAIN.REQUESTED_NO_OUTCOME", true},
    {AuditChainCode::info_entry_txn_rolled_back, "AUDIT.CHAIN.ENTRY_TXN_ROLLED_BACK", true},
}};

// The code string of an id ("" for none or an out-of-range id).
constexpr std::string_view AuditChainCodeString(AuditChainCode id) noexcept {
  const auto at = static_cast<std::size_t>(id);
  return at < kAuditChainCodes.size() && kAuditChainCodes[at].id == id ? kAuditChainCodes[at].code : std::string_view{};
}

}  // namespace scratchbird::storage::page
