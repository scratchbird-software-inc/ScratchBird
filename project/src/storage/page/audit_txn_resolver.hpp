// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "audit_chain.hpp"
#include "transaction_header_record.hpp"
#include "transaction_state_page.hpp"

#include <map>

namespace scratchbird::storage::page {

// SEARCH_KEY: SB_AUDIT_TIP_TXN_RESOLVER (audit P3; closes the X5 gap "no production resolver over the transaction headers"). Classifies an audit entry's transaction by
// its TIP state: found by transaction ORDER (the entry's +64), the UUID checked against the header's (a mismatch, an absent order or an `unused` word = unknown, never
// guessed). States: committed, archived -> committed; rolled_back, dead -> rolled_back (never committed: dead is what a restart makes of an interrupted transaction);
// every other state (starting, active, read-only active, prepared, committing, rolling back, limbo, recovering) -> in_flight. Read-only and thread-safe once built.
class TipAuditTxnResolver final : public AuditTxnResolver {
 public:
  // From the inventory's decoded views: order -> state word, order -> header (any associative containers with those element types).
  template <class Words, class Headers>
  static TipAuditTxnResolver From(const Words& words, const Headers& headers) {
    TipAuditTxnResolver r;
    for (const auto& [order, header] : headers) {
      const auto word = words.find(order);
      if (word == words.end()) continue;
      r.rows_[order] = {header.transaction_uuid, word->second.state};
    }
    return r;
  }
  AuditTxnClass Classify(const Uuid& transaction_uuid, u64 transaction_order) const noexcept override {
    const auto it = rows_.find(transaction_order);
    if (it == rows_.end() || it->second.uuid != transaction_uuid) return AuditTxnClass::unknown;
    switch (it->second.state) {
      case TipStateCode::unused: return AuditTxnClass::unknown;
      case TipStateCode::committed:
      case TipStateCode::archived: return AuditTxnClass::committed;
      case TipStateCode::rolled_back:
      case TipStateCode::dead: return AuditTxnClass::rolled_back;
      default: return AuditTxnClass::in_flight;
    }
  }

 private:
  struct Row {
    Uuid uuid;
    TipStateCode state = TipStateCode::unused;
  };
  std::map<u64, Row> rows_;
};

}  // namespace scratchbird::storage::page
