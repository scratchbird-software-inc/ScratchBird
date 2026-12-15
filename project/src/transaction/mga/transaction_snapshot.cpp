// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#include "transaction_snapshot.hpp"
#include "transaction_inventory_validation.hpp"

#include "uuid.hpp"

#include <algorithm>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace scratchbird::transaction::mga {
namespace {

using scratchbird::core::platform::DiagnosticArgument;
using scratchbird::core::platform::MakeDiagnostic;
using scratchbird::core::platform::Severity;
using scratchbird::core::platform::StatusCode;
using scratchbird::core::platform::Subsystem;
using scratchbird::core::platform::TypedUuid;
using scratchbird::core::platform::UuidKind;
using scratchbird::core::uuid::GenerateDurableEngineIdentityV7;

Status SnapshotOkStatus() {
  return {StatusCode::ok, Severity::info, Subsystem::transaction_mga};
}

Status SnapshotErrorStatus() {
  return {StatusCode::platform_required_feature_missing, Severity::error, Subsystem::transaction_mga};
}

u64 LatestCommittedLocalTransactionId(const LocalTransactionInventory& inventory) {
  u64 latest = kInvalidLocalTransactionId;
  for (const TransactionInventoryEntry& entry : inventory.entries) {
    if (HasCommittedInventoryOutcome(entry) &&
        entry.identity.local_id.valid() &&
        entry.identity.local_id.value > latest) {
      latest = entry.identity.local_id.value;
    }
  }
  return latest;
}

struct PublishedSnapshotVector {
  explicit PublishedSnapshotVector(SnapshotVectorDescriptor value)
      : descriptor(std::move(value)) {}
  const SnapshotVectorDescriptor descriptor;
  bool revoked = false;
  bool publication_released = false;
  std::size_t pins = 0;
};

std::mutex& SnapshotVectorRegistryMutex() {
  static std::mutex mutex;
  return mutex;
}

using SnapshotIdentity = std::array<scratchbird::core::platform::byte, 16>;
static_assert(sizeof(SnapshotIdentity) == 16);
using SnapshotRegistry = std::map<SnapshotIdentity, std::shared_ptr<PublishedSnapshotVector>>;
SnapshotRegistry& SnapshotVectorRegistry() {
  static SnapshotRegistry registry;
  return registry;
}

SnapshotVectorResult SnapshotVectorError(std::string diagnostic_code,
                                         std::string message_key,
                                         std::string detail = {}) {
  SnapshotVectorResult result;
  result.status = SnapshotErrorStatus();
  result.diagnostic = MakeTransactionSnapshotDiagnostic(
      result.status, std::move(diagnostic_code), std::move(message_key),
      std::move(detail));
  return result;
}

bool IsSnapshotOwnerEligible(const TransactionState state) {
  return state == TransactionState::active ||
         state == TransactionState::read_only_active;
}

bool IsActiveSnapshotExclusion(const TransactionState state) {
  return state == TransactionState::active ||
         state == TransactionState::read_only_active;
}

bool IsInDoubtSnapshotExclusion(const TransactionState state) {
  return state == TransactionState::created ||
         state == TransactionState::preparing ||
         state == TransactionState::prepared ||
         state == TransactionState::committing ||
         state == TransactionState::rolling_back ||
         state == TransactionState::limbo ||
         state == TransactionState::recovering;
}

bool IsCanonicalExclusionVector(const std::vector<u64>& values,
                                const u64 publication_ceiling) {
  return std::is_sorted(values.begin(), values.end()) &&
         std::adjacent_find(values.begin(), values.end()) == values.end() &&
         std::all_of(values.begin(), values.end(), [&](const u64 value) {
           return value != kInvalidLocalTransactionId &&
                  value <= publication_ceiling;
         });
}

u64 SnapshotRetentionBoundary(const SnapshotVectorDescriptor& descriptor) {
  // SB_SIMULATED_READER_PERMANENT_NO_WRITE: a memory_simulated owner (number 0) holds nothing back; the others' horizons do.
  u64 boundary = descriptor.memory_simulated_reader
      ? descriptor.oldest_interesting_transaction.value
      : std::min(descriptor.oldest_interesting_transaction.value,
                 descriptor.owning_transaction.value);
  for (const auto id : descriptor.active_excluded_local_transaction_ids)
    boundary = std::min(boundary, id);
  for (const auto id : descriptor.in_doubt_excluded_local_transaction_ids)
    boundary = std::min(boundary, id);
  return boundary;
}

bool SnapshotVectorStructurallyComplete(
    const SnapshotVectorDescriptor& descriptor) {
  if (!descriptor.snapshot_uuid.valid() ||
      descriptor.snapshot_uuid.kind != UuidKind::object ||
      scratchbird::core::uuid::UuidVersion(descriptor.snapshot_uuid.value) != 7 ||
      !descriptor.owning_transaction_uuid.valid() ||
      descriptor.owning_transaction_uuid.kind != UuidKind::transaction ||
      scratchbird::core::uuid::UuidVersion(descriptor.owning_transaction_uuid.value) != 7 ||
      // SB_SIMULATED_READER_PERMANENT_NO_WRITE: a memory_simulated owner is number 0 exactly; any other owner is a valid TIP number.
      (descriptor.memory_simulated_reader ? descriptor.owning_transaction.value != kInvalidLocalTransactionId
                                          : !descriptor.owning_transaction.valid()) ||
      descriptor.snapshot_kind != SnapshotVectorKind::statement_stable ||
      descriptor.publication_inventory_next_local_transaction_id == 0 ||
      descriptor.visible_committed_high_watermark >=
          descriptor.publication_inventory_next_local_transaction_id ||
      descriptor.owning_transaction.value >=
          descriptor.publication_inventory_next_local_transaction_id ||
      !descriptor.oldest_active_transaction.valid() ||
      !descriptor.oldest_interesting_transaction.valid() ||
      !descriptor.oldest_snapshot_transaction.valid() ||
      !descriptor.retention_horizon_transaction.valid() ||
      !descriptor.inventory_authoritative || !descriptor.complete ||
      // SB_SIMULATED_READER_PERMANENT_NO_WRITE: a TIP owner is active, so every horizon is below Next. A memory_simulated reader has no
      // slot: with no active transaction in the file the horizons ARE Next (nothing older is interesting), which is admitted for it only.
      descriptor.oldest_active_transaction.value + (descriptor.memory_simulated_reader ? 0u : 1u) >
          descriptor.publication_inventory_next_local_transaction_id ||
      descriptor.oldest_interesting_transaction.value + (descriptor.memory_simulated_reader ? 0u : 1u) >
          descriptor.publication_inventory_next_local_transaction_id ||
      descriptor.oldest_snapshot_transaction.value + (descriptor.memory_simulated_reader ? 0u : 1u) >
          descriptor.publication_inventory_next_local_transaction_id ||
      descriptor.retention_horizon_transaction.value + (descriptor.memory_simulated_reader ? 0u : 1u) >
          descriptor.publication_inventory_next_local_transaction_id ||
      descriptor.oldest_snapshot_transaction.value !=
          descriptor.retention_horizon_transaction.value ||
      descriptor.oldest_snapshot_transaction.value !=
          SnapshotRetentionBoundary(descriptor) ||
      !IsCanonicalExclusionVector(
          descriptor.active_excluded_local_transaction_ids,
          descriptor.publication_inventory_next_local_transaction_id - 1) ||
      !IsCanonicalExclusionVector(
          descriptor.in_doubt_excluded_local_transaction_ids,
          descriptor.publication_inventory_next_local_transaction_id - 1) ||
      (!descriptor.memory_simulated_reader &&
       !std::binary_search(
           descriptor.active_excluded_local_transaction_ids.begin(),
           descriptor.active_excluded_local_transaction_ids.end(),
           descriptor.owning_transaction.value))) {
    return false;
  }
  std::vector<u64> intersection;
  std::set_intersection(
      descriptor.active_excluded_local_transaction_ids.begin(),
      descriptor.active_excluded_local_transaction_ids.end(),
      descriptor.in_doubt_excluded_local_transaction_ids.begin(),
      descriptor.in_doubt_excluded_local_transaction_ids.end(),
      std::back_inserter(intersection));
  return intersection.empty();
}

}  // namespace

struct PublishedSnapshotPin::Lease {
  explicit Lease(std::shared_ptr<PublishedSnapshotVector> published)
      : published(std::move(published)) {}
  std::shared_ptr<PublishedSnapshotVector> published;
  ~Lease() {
    std::lock_guard<std::mutex> guard(SnapshotVectorRegistryMutex());
    --published->pins;
    if (published->publication_released && published->pins == 0)
      SnapshotVectorRegistry().erase(published->descriptor.snapshot_uuid.value.bytes);
  }
};

PublishedSnapshotPin RetainPublishedSnapshotVector(const TypedUuid& snapshot_uuid) {
  if (!snapshot_uuid.valid() || snapshot_uuid.kind != UuidKind::object) return {};
  std::lock_guard<std::mutex> guard(SnapshotVectorRegistryMutex());
  const auto found = SnapshotVectorRegistry().find(snapshot_uuid.value.bytes);
  if (found == SnapshotVectorRegistry().end() || found->second->revoked ||
      found->second->publication_released ||
      found->second->pins == std::numeric_limits<std::size_t>::max() ||
      !SnapshotVectorStructurallyComplete(found->second->descriptor)) return {};
  auto lease = std::make_shared<PublishedSnapshotPin::Lease>(found->second);
  ++found->second->pins;
  return PublishedSnapshotPin(std::move(lease));
}

SnapshotVectorResult PublishedSnapshotPin::Resolve() const {
  if (!lease_) return SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-UNKNOWN",
                                         "transaction.snapshot_vector.unknown");
  std::lock_guard<std::mutex> guard(SnapshotVectorRegistryMutex());
  const auto& published = *lease_->published;
  if (published.revoked)
    return SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-REVOKED",
                               "transaction.snapshot_vector.revoked");
  SnapshotVectorResult result;
  result.status = SnapshotOkStatus();
  result.descriptor = published.descriptor;
  return result;
}

PublishedSnapshotObservation PublishedSnapshotPin::Observe() const noexcept {
  using E = PublishedSnapshotObservationError;
  if (!lease_) return {E::unknown, nullptr};
  try {
    std::lock_guard<std::mutex> guard(SnapshotVectorRegistryMutex());
    const auto& published = *lease_->published;
    if (published.revoked) return {E::revoked, nullptr};
    return {E::none, &published.descriptor};
  } catch (...) {
    // Lock acquisition is the only throwing operation here. Even failure to
    // construct its exception must not terminate a guarded storage reader.
    return {E::lock_failure, nullptr};
  }
}

void ReleasePublishedSnapshotVector(const TypedUuid& snapshot_uuid) {
  if (!snapshot_uuid.valid() || snapshot_uuid.kind != UuidKind::object) return;
  std::lock_guard<std::mutex> guard(SnapshotVectorRegistryMutex());
  const auto found = SnapshotVectorRegistry().find(snapshot_uuid.value.bytes);
  if (found == SnapshotVectorRegistry().end()) return;
  found->second->publication_released = true;
  if (found->second->pins == 0) SnapshotVectorRegistry().erase(found);
}

PublishedSnapshotHorizonResult PublishedSnapshotRetentionHorizons(
    const LocalTransactionInventory& inventory) {
  PublishedSnapshotHorizonResult result;
  if (const auto reason = ValidateLocalTransactionInventoryStructure(inventory); *reason) {
    const auto invalid = SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-INVENTORY-INVALID",
                                             "transaction.snapshot_vector.inventory_invalid", reason);
    result.status = invalid.status;
    result.diagnostic = invalid.diagnostic;
    return result;
  }
  result.status = SnapshotOkStatus();
  std::lock_guard<std::mutex> guard(SnapshotVectorRegistryMutex());
  for (const auto& [identity, published] : SnapshotVectorRegistry()) {
    (void)identity;
    if (published->revoked) continue;
    const auto& descriptor = published->descriptor;
    // Local transaction numbers repeat across nodes. Only an exact UUID and
    // local-number match binds this snapshot to the supplied inventory.
    const auto owner = std::find_if(inventory.entries.begin(), inventory.entries.end(),
        [&](const auto& entry) {
          return entry.identity.local_id.value == descriptor.owning_transaction.value &&
                 entry.identity.transaction_uuid.kind == UuidKind::transaction &&
                 entry.identity.transaction_uuid.value == descriptor.owning_transaction_uuid.value;
        });
    if (owner == inventory.entries.end()) continue;
    if (inventory.next_local_transaction_id < descriptor.publication_inventory_next_local_transaction_id) {
      const auto stale = SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-STALE",
                                             "transaction.snapshot_vector.stale_inventory_generation");
      result.status = stale.status;
      result.diagnostic = stale.diagnostic;
      result.horizons.clear();
      return result;
    }
    result.horizons.push_back(descriptor.retention_horizon_transaction);
  }
  return result;
}

TransactionSnapshotResult CreateLocalTransactionSnapshot(const LocalTransactionInventory& inventory,
                                                         LocalTransactionId reader_transaction) {
  TransactionSnapshotResult result;
  if (const auto reason = ValidateLocalTransactionInventoryStructure(inventory); *reason) {
    const auto invalid = SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-INVENTORY-INVALID",
                                             "transaction.snapshot_vector.inventory_invalid", reason);
    result.status = invalid.status;
    result.diagnostic = invalid.diagnostic;
    return result;
  }
  result.status = SnapshotOkStatus();
  const auto lookup = LookupLocalTransaction(inventory, reader_transaction);
  if (!lookup.ok()) {
    result.status = lookup.status;
    result.diagnostic = lookup.diagnostic;
    return result;
  }
  if (lookup.entry.state != TransactionState::active &&
      lookup.entry.state != TransactionState::read_only_active &&
      lookup.entry.state != TransactionState::preparing &&
      lookup.entry.state != TransactionState::prepared) {
    result.status = SnapshotErrorStatus();
    result.diagnostic = MakeTransactionSnapshotDiagnostic(result.status,
                                                          "SB-TXN-SNAPSHOT-UNSUPPORTED-STATE",
                                                          "transaction.snapshot.unsupported_state",
                                                          TransactionStateName(lookup.entry.state));
    return result;
  }
  const auto horizons = ComputeLocalTransactionHorizons(inventory);
  if (!horizons.ok()) {
    result.status = horizons.status;
    result.diagnostic = horizons.diagnostic;
    return result;
  }

  const u64 commit_boundary = lookup.entry.stable_snapshot
      ? lookup.entry.begin_visible_through_commit_sequence
      : inventory.next_commit_sequence - 1;
  u64 visible_high_watermark = kInvalidLocalTransactionId;
  for (const auto& entry : inventory.entries)
    if (HasCommittedInventoryOutcome(entry) && entry.commit_sequence <= commit_boundary)
      visible_high_watermark = std::max(visible_high_watermark, entry.identity.local_id.value);

  result.snapshot.reader_transaction = reader_transaction;
  result.snapshot.visible_through_local_transaction =
      MakeLocalTransactionId(visible_high_watermark);
  result.snapshot.transaction_start_visible_through_local_transaction =
      MakeLocalTransactionId(lookup.entry.begin_visible_through_local_transaction_id);
  result.snapshot.oldest_active_transaction = horizons.horizons.oldest_active_transaction;
  result.snapshot.oldest_snapshot_transaction = horizons.horizons.oldest_snapshot_transaction;
  result.snapshot.allow_reader_own_uncommitted = true;
  result.snapshot.visible_through_commit_sequence = commit_boundary;
  result.snapshot.transaction_start_visible_through_commit_sequence =
      lookup.entry.begin_visible_through_commit_sequence;
  result.visibility_snapshot.reader_transaction = reader_transaction;
  result.visibility_snapshot.visible_through_local_transaction_id =
      result.snapshot.visible_through_local_transaction.value;
  result.visibility_snapshot.visible_through_local_transaction_id_is_boundary = true;
  result.visibility_snapshot.allow_reader_own_uncommitted = true;
  result.visibility_snapshot.recovery_context = false;
  result.visibility_snapshot.visible_through_commit_sequence = commit_boundary;
  result.visibility_snapshot.visible_through_commit_sequence_is_boundary = true;
  for (const auto& entry : inventory.entries) {
    if (IsActiveSnapshotExclusion(entry.state) ||
        (HasCommittedInventoryOutcome(entry) && entry.commit_sequence > commit_boundary)) {
      result.visibility_snapshot.active_excluded_local_transaction_ids.push_back(entry.identity.local_id.value);
    } else if (IsInDoubtSnapshotExclusion(entry.state)) {
      result.visibility_snapshot.in_doubt_excluded_local_transaction_ids.push_back(entry.identity.local_id.value);
    }
  }
  std::sort(result.visibility_snapshot.active_excluded_local_transaction_ids.begin(),
            result.visibility_snapshot.active_excluded_local_transaction_ids.end());
  std::sort(result.visibility_snapshot.in_doubt_excluded_local_transaction_ids.begin(),
            result.visibility_snapshot.in_doubt_excluded_local_transaction_ids.end());
  return result;
}

SnapshotPointVisibilityResult CreateSnapshotPointVisibility(const LocalTransactionInventory& inventory) {
  SnapshotPointVisibilityResult result;
  if (const auto reason = ValidateLocalTransactionInventoryStructure(inventory); *reason) {
    const auto invalid = SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-INVENTORY-INVALID",
                                             "transaction.snapshot_vector.inventory_invalid", reason);
    result.status = invalid.status;
    result.diagnostic = invalid.diagnostic;
    return result;
  }
  if (inventory.next_local_transaction_id == 0 || inventory.next_commit_sequence == 0) {
    const auto invalid = SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-INVENTORY-INVALID",
                                             "transaction.snapshot_vector.inventory_invalid");
    result.status = invalid.status;
    result.diagnostic = invalid.diagnostic;
    return result;
  }
  result.status = SnapshotOkStatus();
  auto& view = result.snapshot;
  view.allow_reader_own_uncommitted = false;
  view.recovery_context = false;
  view.visible_through_local_transaction_id = inventory.next_local_transaction_id - 1;
  view.visible_through_local_transaction_id_is_boundary = true;
  view.visible_through_commit_sequence = inventory.next_commit_sequence - 1;
  view.visible_through_commit_sequence_is_boundary = false;
  for (const auto& entry : inventory.entries) {
    if (IsActiveSnapshotExclusion(entry.state))
      view.active_excluded_local_transaction_ids.push_back(entry.identity.local_id.value);
    else if (IsInDoubtSnapshotExclusion(entry.state))
      view.in_doubt_excluded_local_transaction_ids.push_back(entry.identity.local_id.value);
  }
  std::sort(view.active_excluded_local_transaction_ids.begin(), view.active_excluded_local_transaction_ids.end());
  std::sort(view.in_doubt_excluded_local_transaction_ids.begin(), view.in_doubt_excluded_local_transaction_ids.end());
  return result;
}

const char* SnapshotVectorKindName(const SnapshotVectorKind kind) {
  switch (kind) {
    case SnapshotVectorKind::statement_stable:
      return "statement_stable";
    case SnapshotVectorKind::unknown:
      return "unknown";
  }
  return "unknown";
}

bool SnapshotVectorDescriptorEqual(const SnapshotVectorDescriptor& left,
                                   const SnapshotVectorDescriptor& right) {
  return left.snapshot_uuid.kind == right.snapshot_uuid.kind &&
         left.snapshot_uuid.value == right.snapshot_uuid.value &&
         left.owning_transaction_uuid.kind ==
             right.owning_transaction_uuid.kind &&
         left.owning_transaction_uuid.value ==
             right.owning_transaction_uuid.value &&
         left.owning_transaction.value == right.owning_transaction.value &&
         left.visible_committed_high_watermark ==
             right.visible_committed_high_watermark &&
         left.oldest_active_transaction.value ==
             right.oldest_active_transaction.value &&
         left.oldest_interesting_transaction.value ==
             right.oldest_interesting_transaction.value &&
         left.oldest_snapshot_transaction.value ==
             right.oldest_snapshot_transaction.value &&
         left.retention_horizon_transaction.value ==
             right.retention_horizon_transaction.value &&
         left.active_excluded_local_transaction_ids ==
             right.active_excluded_local_transaction_ids &&
         left.in_doubt_excluded_local_transaction_ids ==
             right.in_doubt_excluded_local_transaction_ids &&
         left.snapshot_kind == right.snapshot_kind &&
         left.publication_inventory_next_local_transaction_id ==
             right.publication_inventory_next_local_transaction_id &&
         left.inventory_authoritative == right.inventory_authoritative &&
         left.complete == right.complete &&
         left.memory_simulated_reader == right.memory_simulated_reader;
}

// Issues the snapshot's identity and registers the completed descriptor (the one registry both publishers share).
static SnapshotVectorResult RegisterStatementStableSnapshotDescriptor(
    SnapshotVectorDescriptor descriptor,
    const u64 publication_unix_epoch_millis) {
  constexpr u64 kGenerationAttempts = 32;
  for (u64 attempt = 0; attempt < kGenerationAttempts; ++attempt) {
    const auto generated = GenerateDurableEngineIdentityV7(
        UuidKind::object, publication_unix_epoch_millis + attempt);
    if (!generated.ok()) {
      SnapshotVectorResult result;
      result.status = generated.status;
      result.diagnostic = generated.diagnostic;
      return result;
    }
    const auto key = generated.value.value.bytes;
    std::lock_guard<std::mutex> guard(SnapshotVectorRegistryMutex());
    if (SnapshotVectorRegistry().find(key) != SnapshotVectorRegistry().end()) {
      continue;
    }
    descriptor.snapshot_uuid = generated.value;
    descriptor.inventory_authoritative = true;
    descriptor.complete = true;
    if (!SnapshotVectorStructurallyComplete(descriptor)) {
      return SnapshotVectorError(
          "SB-MGA-SNAPSHOT-VECTOR-INCOMPLETE",
          "transaction.snapshot_vector.incomplete");
    }
    SnapshotVectorRegistry().emplace(
        key, std::make_shared<PublishedSnapshotVector>(descriptor));
    SnapshotVectorResult result;
    result.status = SnapshotOkStatus();
    result.descriptor = std::move(descriptor);
    return result;
  }
  return SnapshotVectorError(
      "SB-MGA-SNAPSHOT-VECTOR-UUID-COLLISION",
      "transaction.snapshot_vector.uuid_collision");
}

SnapshotVectorResult PublishStatementStableSnapshotVector(
    const LocalTransactionInventory& inventory,
    const LocalTransactionId owning_transaction,
    const u64 publication_unix_epoch_millis) {
  if (const auto reason = ValidateLocalTransactionInventoryStructure(inventory); *reason) {
    return SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-INVENTORY-INVALID",
                               "transaction.snapshot_vector.inventory_invalid", reason);
  }
  if (publication_unix_epoch_millis == 0 ||
      inventory.next_local_transaction_id == 0) {
    return SnapshotVectorError(
        "SB-MGA-SNAPSHOT-VECTOR-INVENTORY-INVALID",
        "transaction.snapshot_vector.inventory_invalid");
  }
  const auto owner = LookupLocalTransaction(inventory, owning_transaction);
  if (!owner.ok() || !IsSnapshotOwnerEligible(owner.entry.state)) {
    return SnapshotVectorError(
        "SB-MGA-SNAPSHOT-VECTOR-OWNER-INELIGIBLE",
        "transaction.snapshot_vector.owner_ineligible",
        owner.ok() ? TransactionStateName(owner.entry.state)
                   : std::to_string(owning_transaction.value));
  }
  if (owner.entry.identity.transaction_uuid.kind != UuidKind::transaction ||
      !owner.entry.identity.transaction_uuid.valid() ||
      scratchbird::core::uuid::UuidVersion(owner.entry.identity.transaction_uuid.value) != 7 ||
      inventory.next_local_transaction_id <= owning_transaction.value) {
    return SnapshotVectorError(
        "SB-MGA-SNAPSHOT-VECTOR-OWNER-MISMATCH",
        "transaction.snapshot_vector.owner_mismatch");
  }

  const auto established_snapshot =
      CreateLocalTransactionSnapshot(inventory, owning_transaction);
  if (!established_snapshot.ok()) {
    SnapshotVectorResult result;
    result.status = established_snapshot.status;
    result.diagnostic = established_snapshot.diagnostic;
    return result;
  }
  const auto horizons = ComputeLocalTransactionHorizons(inventory);
  if (!horizons.ok()) {
    SnapshotVectorResult result;
    result.status = horizons.status;
    result.diagnostic = horizons.diagnostic;
    return result;
  }

  SnapshotVectorDescriptor descriptor;
  descriptor.owning_transaction_uuid = owner.entry.identity.transaction_uuid;
  descriptor.owning_transaction = owning_transaction;
  descriptor.visible_committed_high_watermark =
      established_snapshot.snapshot.visible_through_local_transaction.value;
  descriptor.oldest_active_transaction =
      established_snapshot.snapshot.oldest_active_transaction;
  descriptor.oldest_interesting_transaction =
      horizons.horizons.oldest_interesting_transaction;
  descriptor.snapshot_kind = SnapshotVectorKind::statement_stable;
  descriptor.publication_inventory_next_local_transaction_id =
      inventory.next_local_transaction_id;

  descriptor.active_excluded_local_transaction_ids =
      established_snapshot.visibility_snapshot.active_excluded_local_transaction_ids;
  descriptor.in_doubt_excluded_local_transaction_ids =
      established_snapshot.visibility_snapshot.in_doubt_excluded_local_transaction_ids;
  descriptor.oldest_snapshot_transaction =
      MakeLocalTransactionId(SnapshotRetentionBoundary(descriptor));
  descriptor.retention_horizon_transaction = descriptor.oldest_snapshot_transaction;

  return RegisterStatementStableSnapshotDescriptor(std::move(descriptor),
                                                   publication_unix_epoch_millis);
}

// SEARCH_KEY: SB_NATIVE_BEGIN_VIEW_SNAPSHOT (thin-slice S4f). The native TIP does not record what a transaction saw at
// its BEGIN (BuildLocalTransactionInventoryInto never sets stable_snapshot or begin_visible_*, and commit sequences are
// rebuilt from commit times at every read), so the snapshot of a native snapshot_stable transaction cannot be rebuilt
// from the inventory after the begin. The database loop captures it, in memory, when the transaction begins
// (CreateSnapshotPointVisibility over the chains as they stood just before the begin) and this entry publishes the same
// descriptor the inventory form publishes, from that captured value: the visibility lists are the begin view's (plus
// the owner, which the descriptor requires among the active exclusions), the horizons and Next are the live inventory's
// (publication). It shares the registry and the structural check with PublishStatementStableSnapshotVector.
SnapshotVectorResult PublishStatementStableSnapshotVectorFromBeginView(
    const LocalTransactionInventory& inventory,
    const LocalTransactionId owning_transaction,
    const VisibilitySnapshot& begin_view,
    const u64 publication_unix_epoch_millis) {
  if (const auto reason = ValidateLocalTransactionInventoryStructure(inventory); *reason) {
    return SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-INVENTORY-INVALID",
                               "transaction.snapshot_vector.inventory_invalid", reason);
  }
  if (publication_unix_epoch_millis == 0 || inventory.next_local_transaction_id == 0) {
    return SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-INVENTORY-INVALID",
                               "transaction.snapshot_vector.inventory_invalid");
  }
  const auto owner = LookupLocalTransaction(inventory, owning_transaction);
  if (!owner.ok() || !IsSnapshotOwnerEligible(owner.entry.state)) {
    return SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-OWNER-INELIGIBLE",
                               "transaction.snapshot_vector.owner_ineligible",
                               owner.ok() ? TransactionStateName(owner.entry.state)
                                          : std::to_string(owning_transaction.value));
  }
  if (owner.entry.identity.transaction_uuid.kind != UuidKind::transaction ||
      !owner.entry.identity.transaction_uuid.valid() ||
      scratchbird::core::uuid::UuidVersion(owner.entry.identity.transaction_uuid.value) != 7 ||
      inventory.next_local_transaction_id <= owning_transaction.value ||
      !begin_view.visible_through_local_transaction_id_is_boundary ||
      begin_view.visible_through_local_transaction_id >= inventory.next_local_transaction_id) {
    return SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-OWNER-MISMATCH",
                               "transaction.snapshot_vector.owner_mismatch");
  }
  const auto horizons = ComputeLocalTransactionHorizons(inventory);
  if (!horizons.ok()) {
    SnapshotVectorResult result;
    result.status = horizons.status;
    result.diagnostic = horizons.diagnostic;
    return result;
  }
  SnapshotVectorDescriptor descriptor;
  descriptor.owning_transaction_uuid = owner.entry.identity.transaction_uuid;
  descriptor.owning_transaction = owning_transaction;
  descriptor.snapshot_kind = SnapshotVectorKind::statement_stable;
  descriptor.publication_inventory_next_local_transaction_id = inventory.next_local_transaction_id;
  descriptor.active_excluded_local_transaction_ids = begin_view.active_excluded_local_transaction_ids;
  descriptor.in_doubt_excluded_local_transaction_ids = begin_view.in_doubt_excluded_local_transaction_ids;
  // The descriptor requires the owner among the active exclusions (own rows are the reader's, not "others'").
  descriptor.active_excluded_local_transaction_ids.push_back(owning_transaction.value);
  auto& active = descriptor.active_excluded_local_transaction_ids;
  std::sort(active.begin(), active.end());
  active.erase(std::unique(active.begin(), active.end()), active.end());
  // The high watermark is the newest transaction the begin view could see: a committed outcome numbered at or below the
  // begin boundary and in neither exclusion list.
  u64 visible = kInvalidLocalTransactionId;
  for (const auto& entry : inventory.entries) {
    const u64 id = entry.identity.local_id.value;
    if (!HasCommittedInventoryOutcome(entry) || id > begin_view.visible_through_local_transaction_id) continue;
    if (std::binary_search(active.begin(), active.end(), id) ||
        std::binary_search(descriptor.in_doubt_excluded_local_transaction_ids.begin(),
                           descriptor.in_doubt_excluded_local_transaction_ids.end(), id))
      continue;
    visible = std::max(visible, id);
  }
  descriptor.visible_committed_high_watermark = visible;
  descriptor.oldest_active_transaction = horizons.horizons.oldest_active_transaction;
  descriptor.oldest_interesting_transaction = horizons.horizons.oldest_interesting_transaction;
  descriptor.oldest_snapshot_transaction = MakeLocalTransactionId(SnapshotRetentionBoundary(descriptor));
  descriptor.retention_horizon_transaction = descriptor.oldest_snapshot_transaction;
  return RegisterStatementStableSnapshotDescriptor(std::move(descriptor), publication_unix_epoch_millis);
}

// SEARCH_KEY: SB_SIMULATED_READER_PERMANENT_NO_WRITE (SU-1 round 5). The begin-view descriptor of a memory_simulated reader: the visibility
// lists are the begin view's as captured when the memory transaction began (no owner is added: it has no rows), the horizons and Next are
// the live inventory's, the high watermark is computed exactly as for a TIP owner. Shares the registry and the structural check.
SnapshotVectorResult PublishSimulatedReaderSnapshotVectorFromBeginView(
    const LocalTransactionInventory& inventory,
    const TypedUuid& owning_transaction_uuid,
    const VisibilitySnapshot& begin_view,
    const u64 publication_unix_epoch_millis) {
  if (const auto reason = ValidateLocalTransactionInventoryStructure(inventory); *reason) {
    return SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-INVENTORY-INVALID",
                               "transaction.snapshot_vector.inventory_invalid", reason);
  }
  if (publication_unix_epoch_millis == 0 || inventory.next_local_transaction_id == 0) {
    return SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-INVENTORY-INVALID",
                               "transaction.snapshot_vector.inventory_invalid");
  }
  if (owning_transaction_uuid.kind != UuidKind::transaction || !owning_transaction_uuid.valid() ||
      scratchbird::core::uuid::UuidVersion(owning_transaction_uuid.value) != 7 ||
      !begin_view.visible_through_local_transaction_id_is_boundary ||
      begin_view.visible_through_local_transaction_id >= inventory.next_local_transaction_id) {
    return SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-OWNER-MISMATCH",
                               "transaction.snapshot_vector.owner_mismatch");
  }
  // A memory transaction's UUID is never a TIP owner's.
  for (const auto& entry : inventory.entries) {
    if (entry.identity.transaction_uuid.value == owning_transaction_uuid.value) {
      return SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-OWNER-MISMATCH",
                                 "transaction.snapshot_vector.owner_mismatch");
    }
  }
  const auto horizons = ComputeLocalTransactionHorizons(inventory);
  if (!horizons.ok()) {
    SnapshotVectorResult result;
    result.status = horizons.status;
    result.diagnostic = horizons.diagnostic;
    return result;
  }
  SnapshotVectorDescriptor descriptor;
  descriptor.memory_simulated_reader = true;
  descriptor.owning_transaction_uuid = owning_transaction_uuid;
  descriptor.owning_transaction = MakeLocalTransactionId(kInvalidLocalTransactionId);
  descriptor.snapshot_kind = SnapshotVectorKind::statement_stable;
  descriptor.publication_inventory_next_local_transaction_id = inventory.next_local_transaction_id;
  descriptor.active_excluded_local_transaction_ids = begin_view.active_excluded_local_transaction_ids;
  descriptor.in_doubt_excluded_local_transaction_ids = begin_view.in_doubt_excluded_local_transaction_ids;
  auto& active = descriptor.active_excluded_local_transaction_ids;
  std::sort(active.begin(), active.end());
  active.erase(std::unique(active.begin(), active.end()), active.end());
  u64 visible = kInvalidLocalTransactionId;
  for (const auto& entry : inventory.entries) {
    const u64 id = entry.identity.local_id.value;
    if (!HasCommittedInventoryOutcome(entry) || id > begin_view.visible_through_local_transaction_id) continue;
    if (std::binary_search(active.begin(), active.end(), id) ||
        std::binary_search(descriptor.in_doubt_excluded_local_transaction_ids.begin(),
                           descriptor.in_doubt_excluded_local_transaction_ids.end(), id))
      continue;
    visible = std::max(visible, id);
  }
  descriptor.visible_committed_high_watermark = visible;
  descriptor.oldest_active_transaction = horizons.horizons.oldest_active_transaction;
  descriptor.oldest_interesting_transaction = horizons.horizons.oldest_interesting_transaction;
  descriptor.oldest_snapshot_transaction = MakeLocalTransactionId(SnapshotRetentionBoundary(descriptor));
  descriptor.retention_horizon_transaction = descriptor.oldest_snapshot_transaction;
  return RegisterStatementStableSnapshotDescriptor(std::move(descriptor), publication_unix_epoch_millis);
}

SnapshotVectorResult ResolvePublishedSnapshotVector(
    const TypedUuid& snapshot_uuid) {
  if (!snapshot_uuid.valid() || snapshot_uuid.kind != UuidKind::object) {
    return SnapshotVectorError(
        "SB-MGA-SNAPSHOT-VECTOR-UUID-INVALID",
        "transaction.snapshot_vector.uuid_invalid");
  }
  const auto key = snapshot_uuid.value.bytes;
  std::lock_guard<std::mutex> guard(SnapshotVectorRegistryMutex());
  const auto found = SnapshotVectorRegistry().find(key);
  if (found == SnapshotVectorRegistry().end()) {
    return SnapshotVectorError(
        "SB-MGA-SNAPSHOT-VECTOR-UNKNOWN",
        "transaction.snapshot_vector.unknown");
  }
  if (found->second->revoked || found->second->publication_released) {
    return SnapshotVectorError(
        "SB-MGA-SNAPSHOT-VECTOR-REVOKED",
        "transaction.snapshot_vector.revoked");
  }
  if (!SnapshotVectorStructurallyComplete(found->second->descriptor)) {
    return SnapshotVectorError(
        "SB-MGA-SNAPSHOT-VECTOR-INCOMPLETE",
        "transaction.snapshot_vector.incomplete");
  }
  SnapshotVectorResult result;
  result.status = SnapshotOkStatus();
  result.descriptor = found->second->descriptor;
  return result;
}

SnapshotVectorResult ResolveCurrentStatementStableSnapshotVector(
    const LocalTransactionInventory& inventory,
    const TypedUuid& snapshot_uuid,
    const TypedUuid& expected_owning_transaction_uuid,
    const LocalTransactionId expected_owning_transaction) {
  if (const auto reason = ValidateLocalTransactionInventoryStructure(inventory); *reason) {
    return SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-INVENTORY-INVALID",
                               "transaction.snapshot_vector.inventory_invalid", reason);
  }
  auto resolved = ResolvePublishedSnapshotVector(snapshot_uuid);
  if (!resolved.ok()) return resolved;
  const auto& descriptor = resolved.descriptor;
  if (descriptor.snapshot_kind != SnapshotVectorKind::statement_stable ||
      expected_owning_transaction_uuid.kind != UuidKind::transaction ||
      !expected_owning_transaction_uuid.valid() ||
      descriptor.owning_transaction_uuid.value !=
          expected_owning_transaction_uuid.value ||
      descriptor.owning_transaction.value != expected_owning_transaction.value) {
    return SnapshotVectorError(
        "SB-MGA-SNAPSHOT-VECTOR-OWNER-MISMATCH",
        "transaction.snapshot_vector.owner_mismatch");
  }
  if (inventory.next_local_transaction_id == 0 ||
      expected_owning_transaction.value >=
          inventory.next_local_transaction_id ||
      inventory.next_local_transaction_id <
          descriptor.publication_inventory_next_local_transaction_id) {
    return SnapshotVectorError(
        "SB-MGA-SNAPSHOT-VECTOR-STALE",
        "transaction.snapshot_vector.stale_inventory_generation");
  }
  // SB_SIMULATED_READER_PERMANENT_NO_WRITE: a memory_simulated owner has no slot; the descriptor (engine-published, owner 0 exactly) is
  // the record. Its liveness is the receipt's and the database loop's, never the TIP's.
  if (descriptor.memory_simulated_reader) {
    if (expected_owning_transaction.value != kInvalidLocalTransactionId)
      return SnapshotVectorError("SB-MGA-SNAPSHOT-VECTOR-OWNER-MISMATCH", "transaction.snapshot_vector.owner_mismatch");
    return resolved;
  }
  const auto owner = LookupLocalTransaction(inventory, expected_owning_transaction);
  if (!owner.ok() || !IsSnapshotOwnerEligible(owner.entry.state) ||
      owner.entry.identity.transaction_uuid.value !=
          expected_owning_transaction_uuid.value) {
    return SnapshotVectorError(
        "SB-MGA-SNAPSHOT-VECTOR-STALE",
        "transaction.snapshot_vector.stale_owner");
  }
  // Captured exclusion vectors are immutable contents.  Current validation
  // deliberately does not recompute or compare them with the later inventory.
  return resolved;
}

void RevokePublishedSnapshotVectorsForTransaction(
    const TypedUuid& owning_transaction_uuid,
    const LocalTransactionId owning_transaction) {
  if (!owning_transaction_uuid.valid() ||
      owning_transaction_uuid.kind != UuidKind::transaction ||
      !owning_transaction.valid()) {
    return;
  }
  std::lock_guard<std::mutex> guard(SnapshotVectorRegistryMutex());
  for (auto& [key, published] : SnapshotVectorRegistry()) {
    (void)key;
    if (published->descriptor.owning_transaction.value ==
            owning_transaction.value &&
        published->descriptor.owning_transaction_uuid.value ==
            owning_transaction_uuid.value) {
      published->revoked = true;
    }
  }
}

void RevokePublishedSnapshotVector(const TypedUuid& snapshot_uuid) {
  if (!snapshot_uuid.valid() || snapshot_uuid.kind != UuidKind::object) {
    return;
  }
  std::lock_guard<std::mutex> guard(SnapshotVectorRegistryMutex());
  const auto found = SnapshotVectorRegistry().find(
      snapshot_uuid.value.bytes);
  if (found != SnapshotVectorRegistry().end()) {
    found->second->revoked = true;
  }
}

DiagnosticRecord MakeTransactionSnapshotDiagnostic(Status status,
                                                   std::string diagnostic_code,
                                                   std::string message_key,
                                                   std::string detail) {
  std::vector<DiagnosticArgument> arguments;
  if (!detail.empty()) {
    arguments.push_back({"detail", detail});
  }
  return MakeDiagnostic(status.code,
                        status.severity,
                        status.subsystem,
                        std::move(diagnostic_code),
                        std::move(message_key),
                        std::move(arguments),
                        {},
                        "transaction.mga.snapshot");
}

}  // namespace scratchbird::transaction::mga
