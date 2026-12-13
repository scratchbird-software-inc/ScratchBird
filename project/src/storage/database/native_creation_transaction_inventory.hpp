// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "transaction_header_page.hpp"
#include "transaction_horizon.hpp"
#include "transaction_state_page.hpp"
#include "uuid.hpp"

#include <algorithm>
#include <optional>
#include <vector>

namespace scratchbird::storage::database::detail {

// SB_COMPACT_TRANSACTION_STATE_PAGE / SB_TRANSACTION_HEADER_PAGE (owner
// rulings 2026-11-05). The genesis transaction inventory that native create
// writes and that create-recovery rebuilds byte for byte: one transaction-state
// page and one transaction header page.
//  - Transaction 1, the construction transaction, is committed, with its
//    header completed at the later of the creation time and the transaction's
//    begin time (UTC milliseconds -> nanoseconds). Begin time is the
//    transaction UUID's v7 time prefix; the issuer stamps that UUID from its
//    own clock, which can read later than the caller's admitted creation
//    time, and a transaction never completes before it begins (owner Q9 = 1,
//    2026-11-05). A creator that is not a UUIDv7 is refused.
//  - Next is the next transaction number (2).
//  - The stored horizons are OIT, OAT and OST as derived from the in-memory
//    inventory; OAR and OLR are Next (nothing to archive, nothing in limbo);
//    OCT is the minimum of OAT, OST, OLR and OAR (inventory spec §12).
// Only the database and transaction identities and, since SB_NATIVE_POLICY_SNAPSHOT, the genesis policy snapshot (+112)
// are bound in the header: the subsystems that issue the other identities are not bound to transactions.
struct NativeCreationTransactionInventoryImages {
  std::vector<scratchbird::core::platform::byte> state, headers;
};

inline std::optional<NativeCreationTransactionInventoryImages> EncodeNativeCreationTransactionInventory(
    const scratchbird::storage::disk::NativeCommonPageHeader& state_header,
    const scratchbird::storage::disk::NativeCommonPageHeader& header_page_header,
    const scratchbird::core::platform::Uuid& creator, scratchbird::core::platform::u64 next,
    const scratchbird::transaction::mga::LocalTransactionHorizons& derived,
    scratchbird::core::platform::u64 creation_utc_millis,
    const scratchbird::core::platform::Uuid& policy_snapshot_uuid = {}) {
  namespace page = scratchbird::storage::page;
  using scratchbird::core::platform::u64;
  const auto begun = scratchbird::core::uuid::ExtractUuidV7TimePrefix(creator);
  if (!begun.ok) return std::nullopt;
  const u64 completed_millis = std::max<u64>(creation_utc_millis, begun.unix_epoch_millis);
  if (creation_utc_millis == 0 || completed_millis > UINT64_MAX / 1'000'000) return std::nullopt;
  NativeCreationTransactionInventoryImages out;
  page::TipPageFormat f;
  f.header = state_header;
  f.tip_sequence = 0;
  f.next_tip_page = 0;
  f.header_chain_page = header_page_header.page_number;
  page::TipCounters c;
  c.next_transaction = next;
  c.horizons.oldest_interesting = derived.oldest_interesting_transaction.value;
  c.horizons.oldest_active = derived.oldest_active_transaction.value;
  c.horizons.oldest_snapshot = derived.oldest_snapshot_transaction.value;
  c.horizons.oldest_archive_required = next;
  c.horizons.oldest_limbo_resolution = next;
  // SB_NATIVE_COMMIT_SEQUENCE_COUNTER: the construction transaction (order 1) took commit sequence 1 (physical layouts:
  // the initial construction transaction has local id 1 and commit sequence 1, counters 2).
  c.next_commit_sequence = 2;
  c.horizons.oldest_cleanup = std::min<u64>({c.horizons.oldest_active, c.horizons.oldest_snapshot,
                                             c.horizons.oldest_limbo_resolution, c.horizons.oldest_archive_required});
  f.counters = c;
  out.state.resize(state_header.page_size_bytes);
  if (page::FormatTransactionStatePage(f, out.state) != page::TipPageError::none) return std::nullopt;
  // SB_NATIVE_STABLE_SNAPSHOT_FLAG: the construction transaction is a snapshot transaction too. OLD: kTipFlagHasDetailRecord only.
  if (!page::SetTransactionStateWord(out.state, 1, {page::TipStateCode::committed, page::kTipFlagsNativeBegin}).ok())
    return std::nullopt;
  page::TransactionHeaderPageFormat h;
  h.header = header_page_header;
  h.sequence = 0;
  h.next_page = 0;
  out.headers.resize(header_page_header.page_size_bytes);
  if (page::FormatTransactionHeaderPage(h, out.headers) != page::TipPageError::none) return std::nullopt;
  page::TransactionHeaderRecord r;
  r.transaction_order = 1;
  r.database_uuid = state_header.database_uuid;
  r.transaction_uuid = creator;
  // SB_NATIVE_POLICY_SNAPSHOT: +112, the genesis snapshot the same create image carries (nil: a create that wrote none).
  r.policy_snapshot_uuid = policy_snapshot_uuid;
  r.begin_visible_through_commit_sequence = 0;  // no earlier commit
  if (page::CompleteTransactionHeader(r, page::TipStateCode::committed, completed_millis * 1'000'000, 1) !=
      page::TransactionHeaderError::none)
    return std::nullopt;
  if (!page::WriteTransactionHeader(out.headers, r).ok()) return std::nullopt;
  return out;
}

}  // namespace scratchbird::storage::database::detail
