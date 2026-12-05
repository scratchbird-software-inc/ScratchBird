// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R9_AUDIT_HASH_VECTORS (durable writers P1, tests.md A2; size independent).
//
// Known answers for the audit chain's hash and Merkle geometry. The expected values are in audit_chain_vectors.inc, produced by
// audit_chain_vectors.py with python3 hashlib (a second implementation); a separate ctest regenerates the file and diffs it.
//   A2.1 three fixed entries: the engine decodes the python-built bytes, recomputes the entry hash and the payload digest equal to python's,
//        and re-encoding the decoded fields reproduces the bytes exactly
//   A2.2 leaf hash, node hash and their domain separation (leaf(x) != node(x,x); a different entry-domain prefix changes the entry hash)
//   A2.3 page roots and tree hashes for 16 leaf counts including 1,2,3,5,7,8 and 255; the incremental accumulator equals the batch root at EVERY count 1..255
//   A2.4 inclusion paths: every leaf of n=7 and n=255 equals python's path; verification accepts it; a wrong sibling, a short path, a long path and an
//        out-of-range index fail with distinct results
#include "audit_chain_page.hpp"
#include "hash_digest.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "audit_chain_vectors.inc"

namespace {
namespace pg = scratchbird::storage::page;
using pg::AuditHash;
using pg::byte;

int failures = 0;
std::string first;
void Require(bool ok, const std::string& what) {
  if (ok) return;
  ++failures;
  std::printf("  FAIL %s\n", what.c_str());
  if (first.empty()) first = what;
}
std::vector<byte> FromHex(const char* hex) {
  std::vector<byte> out;
  const auto nibble = [](char c) { return c >= 'a' ? c - 'a' + 10 : c - '0'; };
  for (std::size_t i = 0; hex[i] && hex[i + 1]; i += 2) out.push_back(static_cast<byte>(nibble(hex[i]) * 16 + nibble(hex[i + 1])));
  return out;
}
AuditHash Hash(const char* hex) {
  const auto v = FromHex(hex);
  AuditHash h{};
  if (v.size() == 32) std::copy(v.begin(), v.end(), h.begin());
  else Require(false, std::string("bad hex length for ") + hex);
  return h;
}
AuditHash Sha(const std::vector<byte>& in) {
  const auto r = scratchbird::core::hash::ComputeSha256Digest(in);
  AuditHash h{};
  if (r.ok()) std::copy(r.digest.begin(), r.digest.end(), h.begin());
  return h;
}
AuditHash LeafData(unsigned i) {
  std::vector<byte> in{'L', static_cast<byte>(i & 0xff), static_cast<byte>((i >> 8) & 0xff), static_cast<byte>((i >> 16) & 0xff),
                       static_cast<byte>((i >> 24) & 0xff)};
  return Sha(in);
}
}  // namespace

int main() {
  std::printf("PROOF r9_audit_hash_vectors (size independent)\n");
  // A2.1
  {
    std::size_t i = 0;
    for (const auto& v : kAuditVectorEntries) {
      const auto bytes = FromHex(v.entry_hex);
      Require(bytes.size() == 512, "entry vector length " + std::to_string(i));
      const auto d = pg::DecodeAuditEntry(bytes);
      Require(d.status == pg::AuditEntryStatus::ok, "the engine decodes python entry " + std::to_string(i));
      const auto hash = pg::AuditEntryHash(bytes);
      Require(hash && *hash == Hash(v.hash_hex), "entry hash equals python's, entry " + std::to_string(i));
      const bool evicted = i == 3;  // the evicted copy keeps the ORIGINAL payload digest in its digest field and has no payload to recompute it from
      const auto digest = pg::AuditPayloadDigest(bytes);
      if (!evicted) Require(digest && *digest == Hash(v.digest_hex), "payload digest equals python's, entry " + std::to_string(i));
      else Require(std::equal(bytes.begin() + 352, bytes.begin() + 384, Hash(v.digest_hex).begin()), "the evicted entry keeps python's original payload digest");
      if (d.entry && !evicted) {
        std::vector<byte> again(512);
        const auto code = pg::EncodeAuditEntry(*d.entry, std::span<byte, 512>(again.data(), 512));
        Require(code == pg::AuditChainCode::none && again == bytes, "re-encoding the decoded fields reproduces python's bytes, entry " + std::to_string(i));
      }
      ++i;
    }
    // the fourth vector is an EVICTED copy of entry 1: it decodes, keeps entry 1's hash and digest, and its payload is zero
    {
      const auto ev = pg::DecodeAuditEntry(FromHex(kAuditVectorEntries[3].entry_hex));
      const auto e1d = pg::DecodeAuditEntry(FromHex(kAuditVectorEntries[1].entry_hex));
      Require(ev.entry && e1d.entry && (ev.entry->flags & pg::kAuditFlagPayloadEvicted) && ev.entry->entry_hash == e1d.entry->entry_hash &&
                  ev.entry->payload_digest == e1d.entry->payload_digest && ev.entry->payload == std::array<std::uint64_t, 16>{},
              "an evicted entry keeps the hash and the digest and has no payload");
    }
    // the python entries chain: entry 1's prev is entry 0's hash, entry 2's is entry 1's
    const auto e0 = pg::DecodeAuditEntry(FromHex(kAuditVectorEntries[0].entry_hex));
    const auto e1 = pg::DecodeAuditEntry(FromHex(kAuditVectorEntries[1].entry_hex));
    Require(e0.entry && e1.entry && e1.entry->prev_entry_hash == e0.entry->entry_hash, "python's chain links entry 1 to entry 0");
  }
  // A2.2
  {
    for (unsigned i = 0; i < 8; ++i) {
      Require(LeafData(i) == Hash(kAuditVectorLeaves[i].leaf_hex), "leaf data " + std::to_string(i));
      const auto leaf = pg::AuditLeafHash(LeafData(i));
      Require(leaf && *leaf == Hash(kAuditVectorLeaves[i].leafhash_hex), "leaf hash " + std::to_string(i));
    }
    const auto n01 = pg::AuditNodeHash(LeafData(0), LeafData(1));
    const auto n11 = pg::AuditNodeHash(LeafData(1), LeafData(1));
    const auto leaf0 = pg::AuditLeafHash(LeafData(0));
    const auto leaf1 = pg::AuditLeafHash(LeafData(1));
    Require(n01 && *n01 == Hash(kAuditVectorNode01), "node hash (0,1)");
    Require(n11 && *n11 == Hash(kAuditVectorNode11), "node hash (1,1)");
    Require(leaf0 && *leaf0 == Hash(kAuditVectorLeafOfLeaf0), "leaf of leaf 0");
    Require(leaf1 && n11 && *leaf1 != *n11, "leaf(x) != node(x,x): domain separation");
    // an entry hash computed with a different domain prefix differs
    const auto bytes = FromHex(kAuditVectorEntries[0].entry_hex);
    std::vector<byte> other;
    const char domain[] = {'S', 'B', 'A', 'U', 'D', '2', 0, 'e', 'n', 't', 'r', 'y'};
    other.insert(other.end(), domain, domain + sizeof(domain));
    other.insert(other.end(), bytes.begin(), bytes.begin() + 224);
    other.insert(other.end(), bytes.begin() + 352, bytes.begin() + 416);
    Require(Sha(other) != Hash(kAuditVectorEntries[0].hash_hex), "a different domain prefix changes the entry hash");
    // the payload bytes are NOT in the entry hash (an evicted payload keeps the chain verifiable)
    auto evicted = bytes;
    std::fill(evicted.begin() + 224, evicted.begin() + 352, byte{0});
    const auto h = pg::AuditEntryHash(evicted);
    Require(h && *h == Hash(kAuditVectorEntries[0].hash_hex), "payload bytes are outside the entry hash");
    // entry hash covers the prev hash and the digest
    auto changed = bytes;
    changed[384] ^= 1;
    const auto hc = pg::AuditEntryHash(changed);
    Require(hc && *hc != Hash(kAuditVectorEntries[0].hash_hex), "the entry hash covers prev_entry_hash");
    Require(!pg::AuditEntryHash(std::vector<byte>(100)).has_value(), "a wrong-sized entry has no hash");
  }
  // A2.3
  {
    std::vector<AuditHash> leaves;
    for (unsigned i = 0; i < 255; ++i) leaves.push_back(LeafData(i));
    for (const auto& v : kAuditVectorRoots) {
      const auto span = std::span<const AuditHash>(leaves).first(v.leaf_count);
      const auto root = pg::AuditPageRoot(span);
      const auto tree = pg::AuditMerkleTreeHash(span);
      Require(root && *root == Hash(v.root_hex), "page root for " + std::to_string(v.leaf_count) + " leaves");
      Require(tree && *tree == Hash(v.tree_hex), "tree hash for " + std::to_string(v.leaf_count) + " leaves");
      if (tree && root) {
        const auto wrapped = pg::AuditPageRootFromTree(*tree);
        Require(wrapped && *wrapped == *root, "page root wraps the tree hash");
        Require(*tree != *root, "page root is domain separated from the tree hash");
      }
    }
    Require(!pg::AuditPageRoot(std::span<const AuditHash>{}).has_value(), "an empty page has no root");
    pg::AuditMerkleAccumulator acc;
    for (unsigned n = 1; n <= 255; ++n) {
      Require(acc.Add(leaves[n - 1]), "accumulator add");
      const auto batch = pg::AuditPageRoot(std::span<const AuditHash>(leaves).first(n));
      const auto inc = acc.Root();
      if (!(batch && inc && *batch == *inc)) {
        Require(false, "incremental root equals batch root at n=" + std::to_string(n));
        break;
      }
    }
    Require(acc.count() == 255, "accumulator count");
    acc.Reset();
    Require(acc.count() == 0 && !acc.Root().has_value(), "accumulator reset");
  }
  // A2.4
  {
    std::vector<AuditHash> leaves;
    for (unsigned i = 0; i < 255; ++i) leaves.push_back(LeafData(i));
    for (const auto& p : kAuditVectorProofs) {
      const auto span = std::span<const AuditHash>(leaves).first(p.leaf_count);
      const auto path = pg::AuditInclusionPath(span, p.index);
      Require(path && path->size() == p.path_length, "path length n=" + std::to_string(p.leaf_count) + " i=" + std::to_string(p.index));
      if (!path) continue;
      const auto expected = FromHex(p.path_hex);
      std::vector<byte> flat;
      for (const auto& h : *path) flat.insert(flat.end(), h.begin(), h.end());
      Require(flat == expected, "path equals python's n=" + std::to_string(p.leaf_count) + " i=" + std::to_string(p.index));
      const auto root = *pg::AuditPageRoot(span);
      Require(pg::AuditVerifyInclusion(leaves[p.index], p.index, p.leaf_count, *path, root) == pg::AuditProofResult::ok,
              "verify n=" + std::to_string(p.leaf_count) + " i=" + std::to_string(p.index));
      if (p.leaf_count == 7 || p.index % 17 == 0) {
        if (!path->empty()) {
          auto bad = *path;
          bad[0][0] ^= 1;
          Require(pg::AuditVerifyInclusion(leaves[p.index], p.index, p.leaf_count, bad, root) == pg::AuditProofResult::root_mismatch, "wrong sibling");
          auto shorter = *path;
          shorter.pop_back();
          Require(pg::AuditVerifyInclusion(leaves[p.index], p.index, p.leaf_count, shorter, root) == pg::AuditProofResult::bad_path_length, "short path");
        }
        auto longer = *path;
        longer.push_back(root);
        Require(pg::AuditVerifyInclusion(leaves[p.index], p.index, p.leaf_count, longer, root) == pg::AuditProofResult::bad_path_length, "long path");
        Require(pg::AuditVerifyInclusion(leaves[p.index], p.leaf_count, p.leaf_count, *path, root) == pg::AuditProofResult::bad_leaf_index, "index out of range");
        const std::size_t other = (p.index + 1) % p.leaf_count;
        if (other != p.index)
          Require(pg::AuditVerifyInclusion(leaves[p.index], other, p.leaf_count, *path, root) != pg::AuditProofResult::ok, "wrong index with the same path");
        AuditHash wrong_leaf = leaves[p.index];
        wrong_leaf[5] ^= 1;
        Require(pg::AuditVerifyInclusion(wrong_leaf, p.index, p.leaf_count, *path, root) == pg::AuditProofResult::root_mismatch, "altered leaf");
      }
    }
    Require(!pg::AuditInclusionPath(std::span<const AuditHash>(leaves).first(3), 3).has_value(), "no path for an index past the end");
  }
  std::printf("PROOF_%s r9_audit_hash_vectors failures=%d\n", failures == 0 ? "GREEN" : "RED", failures);
  if (failures) std::printf("FIRST_FAILING_LINE %s\n", first.c_str());
  return failures == 0 ? 0 : 1;
}
