// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "runtime_platform.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace scratchbird::storage::page {

// SEARCH_KEY: SB_AUDIT_CHAIN_HASH
// Durable writers P1 (owner 2026-12-04: SHA-256, domain prefixes, hash-linked entries, a per-page RFC 6962 Merkle root
// cited by the next page; geometry proposed by the implementation, owner-ratified 2026-12-04).
//   entry hash  = SHA-256("SBAUD1\0entry" || entry[0..223] || entry[352..415])   (the payload bytes are NOT hashed, their
//                  digest is: an evicted payload keeps the chain verifiable; the flags word is hashed with bit 2 = payload_evicted CLEARED)
//   leaf        = SHA-256(0x00 || entry hash)
//   node        = SHA-256(0x01 || left || right)
//   MTH(n)      = RFC 6962 section 2.1 (split at the largest power of two below n)
//   page root   = SHA-256("SBAUD1\0page" || MTH)      (domain separated from every entry/leaf/node)
//   payload digest = SHA-256(entry[224..351])
// All functions are pure and allocation-light; a provider failure returns nullopt (never a partial digest).
using AuditHash = std::array<scratchbird::core::platform::byte, 32>;

inline constexpr std::size_t kAuditEntryBytes = 512;

std::optional<AuditHash> AuditEntryHash(std::span<const scratchbird::core::platform::byte> entry) noexcept;
std::optional<AuditHash> AuditPayloadDigest(std::span<const scratchbird::core::platform::byte> entry) noexcept;
std::optional<AuditHash> AuditLeafHash(const AuditHash& entry_hash) noexcept;
std::optional<AuditHash> AuditNodeHash(const AuditHash& left, const AuditHash& right) noexcept;
// RFC 6962 MTH over leaf data = entry hashes (the leaf hash 0x00 is applied inside). Empty input: SHA-256 of nothing.
std::optional<AuditHash> AuditMerkleTreeHash(std::span<const AuditHash> entry_hashes) noexcept;
std::optional<AuditHash> AuditPageRoot(std::span<const AuditHash> entry_hashes) noexcept;
// Wraps an MTH into the page root (the domain-separated form).
std::optional<AuditHash> AuditPageRootFromTree(const AuditHash& tree_hash) noexcept;

// Inclusion path of entry `index` of `entry_hashes` (RFC 6962 section 2.1.1: siblings from the leaf upward).
std::optional<std::vector<AuditHash>> AuditInclusionPath(std::span<const AuditHash> entry_hashes, std::size_t index) noexcept;

enum class AuditProofResult : std::uint8_t { ok, bad_leaf_index, bad_path_length, root_mismatch, hash_failure };
// Recomputes the page root from (entry hash, index, leaf count, path) and compares it with `page_root`.
AuditProofResult AuditVerifyInclusion(const AuditHash& entry_hash, std::size_t index, std::size_t leaf_count,
                                      std::span<const AuditHash> path, const AuditHash& page_root) noexcept;

// The incremental accumulator the chain state keeps for the tail page: leaves are appended one by one (O(log n) state) and
// Root() is the page root of the leaves so far. Equal to AuditPageRoot over the same leaves.
class AuditMerkleAccumulator {
 public:
  bool Add(const AuditHash& entry_hash) noexcept;  // false on a hash provider failure
  std::size_t count() const noexcept { return count_; }
  std::optional<AuditHash> Root() const noexcept;  // page root; nullopt when empty or on failure
  void Reset() noexcept { count_ = 0; stack_.clear(); }

 private:
  std::size_t count_ = 0;
  std::vector<std::pair<AuditHash, std::size_t>> stack_;  // (subtree hash, leaf count), perfect subtrees of decreasing size
};

}  // namespace scratchbird::storage::page
