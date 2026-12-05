// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "audit_chain_hash.hpp"

#include "hash_digest_parts.hpp"

#include <algorithm>
#include <cstring>

namespace scratchbird::storage::page {
namespace {
using scratchbird::core::hash::HashDigestSegment;
using scratchbird::core::platform::byte;

constexpr char kEntryDomain[] = {'S', 'B', 'A', 'U', 'D', '1', '\0', 'e', 'n', 't', 'r', 'y'};
constexpr char kPageDomain[] = {'S', 'B', 'A', 'U', 'D', '1', '\0', 'p', 'a', 'g', 'e'};
constexpr byte kLeafPrefix = 0x00;
constexpr byte kNodePrefix = 0x01;

std::optional<AuditHash> Digest(const HashDigestSegment* segments, std::size_t count) noexcept {
  const auto r = scratchbird::core::hash::ComputeSha256DigestPartsNative(segments, count);
  if (!r.ok()) return std::nullopt;
  AuditHash out;
  std::copy(r.digest.begin(), r.digest.end(), out.begin());
  return out;
}

// Largest power of two strictly below n (n >= 2).
std::size_t Split(std::size_t n) noexcept {
  std::size_t k = 1;
  while (k * 2 < n) k *= 2;
  return k;
}

// MTH over the leaves [0, n) of `hashes` (n >= 1).
std::optional<AuditHash> Mth(std::span<const AuditHash> hashes) noexcept {
  if (hashes.size() == 1) {
    const auto leaf = AuditLeafHash(hashes[0]);
    return leaf;
  }
  const std::size_t k = Split(hashes.size());
  const auto left = Mth(hashes.first(k));
  const auto right = Mth(hashes.subspan(k));
  if (!left || !right) return std::nullopt;
  return AuditNodeHash(*left, *right);
}

bool Path(std::span<const AuditHash> hashes, std::size_t index, std::vector<AuditHash>& out) noexcept {
  if (hashes.size() == 1) return true;
  const std::size_t k = Split(hashes.size());
  std::optional<AuditHash> sibling;
  if (index < k) {
    if (!Path(hashes.first(k), index, out)) return false;
    sibling = Mth(hashes.subspan(k));
  } else {
    if (!Path(hashes.subspan(k), index - k, out)) return false;
    sibling = Mth(hashes.first(k));
  }
  if (!sibling) return false;
  out.push_back(*sibling);
  return true;
}

// Recomputes the subtree hash of a leaf of an n-leaf tree from the path (RFC 6962 verification, recursive form).
bool Rebuild(AuditHash leaf, std::size_t index, std::size_t n, std::span<const AuditHash> path, AuditHash& out) noexcept {
  if (n == 1) {
    if (!path.empty()) return false;
    out = leaf;
    return true;
  }
  if (path.empty()) return false;
  const std::size_t k = Split(n);
  const AuditHash sibling = path.back();
  AuditHash inner;
  if (index < k) {
    if (!Rebuild(leaf, index, k, path.first(path.size() - 1), inner)) return false;
    const auto node = AuditNodeHash(inner, sibling);
    if (!node) return false;
    out = *node;
  } else {
    if (!Rebuild(leaf, index - k, n - k, path.first(path.size() - 1), inner)) return false;
    const auto node = AuditNodeHash(sibling, inner);
    if (!node) return false;
    out = *node;
  }
  return true;
}

std::size_t ExpectedPathLength(std::size_t index, std::size_t n) noexcept {
  if (n <= 1) return 0;
  const std::size_t k = Split(n);
  return 1 + (index < k ? ExpectedPathLength(index, k) : ExpectedPathLength(index - k, n - k));
}
}  // namespace

std::optional<AuditHash> AuditEntryHash(std::span<const byte> entry) noexcept {
  if (entry.size() != kAuditEntryBytes) return std::nullopt;
  // The flags word (+40..43) is hashed with bit 2 (payload_evicted) CLEARED: evicting a payload (zero it, set the bit, keep its digest) leaves the
  // entry hash, and so the chain, verifiable (the spec capability: a tamper-evident evict keeps the position).
  byte flags[4] = {entry[40], entry[41], entry[42], entry[43]};
  flags[0] = static_cast<byte>(flags[0] & ~byte{0x04});
  const HashDigestSegment segments[5] = {
      {reinterpret_cast<const byte*>(kEntryDomain), sizeof(kEntryDomain)},
      {entry.data(), 40},
      {flags, 4},
      {entry.data() + 44, 180},
      {entry.data() + 352, 64},
  };
  return Digest(segments, 5);
}

std::optional<AuditHash> AuditPayloadDigest(std::span<const byte> entry) noexcept {
  if (entry.size() != kAuditEntryBytes) return std::nullopt;
  const HashDigestSegment segment{entry.data() + 224, 128};
  return Digest(&segment, 1);
}

std::optional<AuditHash> AuditLeafHash(const AuditHash& entry_hash) noexcept {
  const HashDigestSegment segments[2] = {{&kLeafPrefix, 1}, {entry_hash.data(), entry_hash.size()}};
  return Digest(segments, 2);
}

std::optional<AuditHash> AuditNodeHash(const AuditHash& left, const AuditHash& right) noexcept {
  const HashDigestSegment segments[3] = {{&kNodePrefix, 1}, {left.data(), left.size()}, {right.data(), right.size()}};
  return Digest(segments, 3);
}

std::optional<AuditHash> AuditMerkleTreeHash(std::span<const AuditHash> entry_hashes) noexcept {
  if (entry_hashes.empty()) return std::nullopt;
  return Mth(entry_hashes);
}

std::optional<AuditHash> AuditPageRootFromTree(const AuditHash& tree_hash) noexcept {
  const HashDigestSegment segments[2] = {{reinterpret_cast<const byte*>(kPageDomain), sizeof(kPageDomain)},
                                         {tree_hash.data(), tree_hash.size()}};
  return Digest(segments, 2);
}

std::optional<AuditHash> AuditPageRoot(std::span<const AuditHash> entry_hashes) noexcept {
  const auto tree = AuditMerkleTreeHash(entry_hashes);
  if (!tree) return std::nullopt;
  return AuditPageRootFromTree(*tree);
}

std::optional<std::vector<AuditHash>> AuditInclusionPath(std::span<const AuditHash> entry_hashes, std::size_t index) noexcept {
  if (index >= entry_hashes.size()) return std::nullopt;
  try {
    std::vector<AuditHash> path;
    if (!Path(entry_hashes, index, path)) return std::nullopt;
    return path;
  } catch (...) {
    return std::nullopt;
  }
}

AuditProofResult AuditVerifyInclusion(const AuditHash& entry_hash, std::size_t index, std::size_t leaf_count,
                                      std::span<const AuditHash> path, const AuditHash& page_root) noexcept {
  if (leaf_count == 0 || index >= leaf_count) return AuditProofResult::bad_leaf_index;
  if (path.size() != ExpectedPathLength(index, leaf_count)) return AuditProofResult::bad_path_length;
  const auto leaf = AuditLeafHash(entry_hash);
  if (!leaf) return AuditProofResult::hash_failure;
  AuditHash tree;
  if (!Rebuild(*leaf, index, leaf_count, path, tree)) return AuditProofResult::bad_path_length;
  const auto root = AuditPageRootFromTree(tree);
  if (!root) return AuditProofResult::hash_failure;
  return *root == page_root ? AuditProofResult::ok : AuditProofResult::root_mismatch;
}

bool AuditMerkleAccumulator::Add(const AuditHash& entry_hash) noexcept {
  try {
    const auto leaf = AuditLeafHash(entry_hash);
    if (!leaf) return false;
    auto subtree = *leaf;
    std::size_t size = 1;
    // Merge equal-sized perfect subtrees (binary counter); RFC 6962 splitting on a left-complete tree yields the same root.
    while (!stack_.empty() && stack_.back().second == size) {
      const auto node = AuditNodeHash(stack_.back().first, subtree);
      if (!node) return false;
      subtree = *node;
      size *= 2;
      stack_.pop_back();
    }
    stack_.emplace_back(subtree, size);
    ++count_;
    return true;
  } catch (...) {
    return false;
  }
}

std::optional<AuditHash> AuditMerkleAccumulator::Root() const noexcept {
  if (stack_.empty()) return std::nullopt;
  // Fold the perfect subtrees right to left: MTH of a non-power-of-two n is node(MTH(left perfect part), MTH(rest)).
  AuditHash acc = stack_.back().first;
  for (std::size_t i = stack_.size() - 1; i > 0; --i) {
    const auto node = AuditNodeHash(stack_[i - 1].first, acc);
    if (!node) return std::nullopt;
    acc = *node;
  }
  return AuditPageRootFromTree(acc);
}

}  // namespace scratchbird::storage::page
