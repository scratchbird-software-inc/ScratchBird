// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "native_filespace_initialization.hpp"
#include "allocation_map_inplace_page.hpp"
#include "disk_device.hpp"
#include "hash_digest.hpp"
#include "uuid.hpp"
#include <algorithm>
#include <limits>
#include <new>
#include <set>
#include <stdexcept>

namespace scratchbird::storage::database {
namespace {
using namespace core::platform;
using E = NativeFilespaceInitializationError;
using S = page::NativeAllocationState;

NativeFilespaceInitializationResult Fail(E error) {
  NativeFilespaceInitializationResult result;
  result.error = error;
  return result;
}

bool V7(const Uuid& id) { return core::uuid::IsEngineIdentityUuid(id); }
}  // namespace

NativeFilespaceInitializationResult InitializeNativeFilespaceOnOpenDevice(
    disk::FileDevice& device, const NativeFilespaceInitializationRequest& request,
    u64 budget, core::uuid::StandaloneUuidV7Issuer& issuer) noexcept {
  try {
    const auto guard = device.AcquireOperationGuard();
    const auto& b = request.bootstrap;
    if (disk::ValidateFilespaceBootstrap(b) != disk::FilespaceBootstrapError::none ||
        b.lifecycle_state != 7 || !V7(request.operation_uuid) || !V7(request.writer_uuid) ||
        !V7(request.creator.transaction_uuid.value) ||
        !V7(request.policy_snapshot_uuid) || issuer.binding().database_uuid != b.database_uuid ||
        issuer.binding().policy_snapshot_uuid != request.policy_snapshot_uuid ||
        request.creator.transaction_uuid.kind != UuidKind::transaction ||
        !request.creator.local_id.value ||
        request.creator.scope != transaction::mga::TransactionScope::local_node ||
        !request.creation_utc_millis || request.creation_utc_millis > 0xffffffffffffULL)
      return Fail(E::invalid_request);
    if (b.flags & disk::FilespaceBootstrapFlag::cluster_authority_required)
      return Fail(E::cluster_requires_authority);
    // SB_NATIVE_DATA_FILE_OWNERSHIP (owner 2026-11-13, S1): native files are
    // built only on a device that owns them by its data-file flock alone
    // (FileDevice::Open(..., native_data_file)), never one that made a lock file.
    if (!device.is_open() || device.read_only() ||
        !device.native_data_file_owner()) return Fail(E::invalid_device);
    const auto existing = device.Size();
    if (!existing.ok()) return Fail(E::io_failure);
    // OLD: any non-empty device was device_not_empty. NEW (P4a): a device of exactly the caller's native reservation is accepted (checked below,
    // against total * size).
    if (existing.size_bytes && existing.size_bytes != request.reserved_bytes) return Fail(E::device_not_empty);

    // W4d-3b (owner Q28 = 1, 2026-11-08): the maps are the in-place family
    // (SB_ALLOCATION_MAP_IN_PLACE), written exactly as the native create
    // writes them: one slot, with room for a record, per covered page.
    const u64 size = b.page_size_bytes, total = request.total_pages;
    const u64 coverage = page::AllocationMapInplaceSlotsPerPage(static_cast<u32>(size));
    if (!coverage || !total || total > std::numeric_limits<u64>::max() / size ||
        !disk::CheckFileDeviceExtent(total * size, 0).ok())
      return Fail(E::invalid_capacity);
    const u64 count = total / coverage + (total % coverage != 0);
    // SB_CLARIFY_PAGE_ZERO_REGION_SMALL_PAGE_SIZES: the pages of the page-zero region after page zero (page 1 at 4096,
    // none at 8192+) are allocated to the filespace; the first map page is page 1+reserved (OLD: always page 1).
    const u64 reserved = disk::FilespacePageZeroRegionPages(size) - 1;
    if (count + reserved >= total) return Fail(E::invalid_capacity);  // OLD: count >= total
    if (request.reserved_bytes && request.reserved_bytes != total * size) return Fail(E::invalid_capacity);  // NEW (P4a)
    if (budget / size < 2 || count > budget / size - 2 ||
        count > std::numeric_limits<std::size_t>::max() - 1)
      return Fail(E::resource_exhausted);

    // Resolve every identity and encode every metadata image before any write.
    std::set<Uuid> ids{b.database_uuid, b.filespace_uuid, b.page_size_profile_uuid,
                      b.checksum_profile_uuid, request.operation_uuid, request.writer_uuid,
                      request.creator.transaction_uuid.value, request.policy_snapshot_uuid};
    if (ids.size() != 8) return Fail(E::invalid_request);
    if (!b.encryption_profile_uuid.is_nil()) ids.insert(b.encryption_profile_uuid);
    const auto issue = [&](UuidKind kind) -> std::optional<Uuid> {
      const auto id = issuer.Issue(kind);
      if (id.error == core::uuid::StandaloneUuidV7Error::resource_exhausted) throw E::resource_exhausted;
      if (!id.ok() || !ids.insert(id.value->value).second) return {};
      return id.value->value;
    };
    const auto zero_id = issue(UuidKind::page), map_id = issue(UuidKind::object);
    if (!zero_id || !map_id) return Fail(E::identity_failure);
    std::vector<Uuid> pages, allocations;
    pages.reserve(count);
    allocations.reserve(count + reserved + 1);
    std::vector<Uuid> reserved_pages;
    for (u64 i = 0; i < reserved; ++i) {
      const auto id = issue(UuidKind::page);
      if (!id) return Fail(E::identity_failure);
      reserved_pages.push_back(*id);
    }
    for (u64 i = 0; i < count; ++i) {
      const auto id = issue(UuidKind::page);
      if (!id) return Fail(E::identity_failure);
      pages.push_back(*id);
    }
    for (u64 i = 0; i <= count + reserved; ++i) {  // OLD: i <= count
      const auto id = issue(UuidKind::object);
      if (!id) return Fail(E::identity_failure);
      allocations.push_back(*id);
    }

    disk::FilespacePageZero zero;
    zero.bootstrap = b;
    zero.page_uuid = *zero_id;
    zero.creation_operation_uuid = request.operation_uuid;
    zero.writer_identity_uuid = request.writer_uuid;
    zero.page_generation = zero.root_set_generation = 1;
    zero.total_pages = total;
    zero.free_pages = total - count - 1 - reserved;  // OLD: total - count - 1
    zero.creation_utc_millis = request.creation_utc_millis;
    zero.roots.push_back({3, 3, b.filespace_uuid, 1 + reserved, 1, b.page_size_profile_uuid, *map_id});  // OLD: page 1
    auto zero_image = disk::EncodeFilespacePageZero(zero);
    if (!zero_image.ok()) return Fail(E::encoding_failure);

    // Map page i covers pages i * coverage onward and links the next map page
    // by number and generation (no digest: the family is edited in place).
    std::vector<std::vector<byte>> images(count);
    for (u64 i = 0; i < count; ++i) {
      page::AllocationMapInplaceFormat f;
      f.header = {b.page_size_bytes, 3, b.database_uuid, b.filespace_uuid,
                  pages[i], i + 1 + reserved, 1, 0, b.page_size_profile_uuid};  // OLD: i + 1
      f.object_uuid = *map_id;
      f.sequence = i;
      f.first_page = i * coverage;
      // NEW (growth S2, SB_CLARIFY_ALLOCATION_MAP_V2): full coverage (family version 2); the last map's slots past total are beyond extent.
      // OLD: f.slots = min(coverage, total - first) (a short last map, version 1).
      f.slots = static_cast<u32>(coverage);
      f.total_pages = total;
      f.creator_transaction_uuid = request.creator.transaction_uuid.value;
      f.creator_local_transaction_id = request.creator.local_id.value;
      if (i + 1 < count) {
        f.next_page = i + 2 + reserved;  // OLD: i + 2
        f.next_generation = 1;
      }
      std::vector<S> states(f.slots, S::free);
      std::vector<page::NativeAllocationRecord> records;
      const auto end = std::min(f.first_page + f.slots, count + 1 + reserved);  // OLD: count + 1
      for (u64 n = f.first_page; n < end; ++n) {
        states[n - f.first_page] = S::allocated;
        const bool zero_region = n <= reserved;  // page zero and the pages of its region
        records.push_back(
            {n, allocations[n], n == 0 ? *zero_id : zero_region ? reserved_pages[n - 1] : pages[n - 1 - reserved],
             zero_region ? b.filespace_uuid : *map_id,
             request.creator.transaction_uuid.value, request.creator.local_id.value,
             1, 0, zero_region ? (b.filespace_role <= 4 ? 1u : 2u) : 3u});
      }
      images[i].resize(size);
      const auto encoded = page::EncodeAllocationMapInplacePage(f, states, records, images[i]);
      if (encoded != page::NativeAllocationError::none) {
        auto result = Fail(E::encoding_failure);
        result.allocation_error = encoded;
        return result;
      }
    }
    const auto zero_hash = core::hash::ComputeSha256Digest(*zero_image.bytes);
    if (!zero_hash.ok()) return Fail(E::hash_failure);
    const NativeFilespaceInitializationReceipt receipt{
        b.database_uuid, b.filespace_uuid, *zero_id, *map_id,
        request.operation_uuid, request.writer_uuid, request.creator, zero.roots.front(),
        zero_hash.digest, total, zero.free_pages, count};

    // No truncate/retry of nonempty bytes. A failed physical attempt belongs
    // to creation recovery; this primitive cannot certify activation.
    std::vector<byte> scratch(size, 0);
    const auto write = [&](u64 number, const auto& bytes) {
      const auto io = device.WriteAt(number * size, bytes.data(), bytes.size());
      return io.ok() && io.bytes_transferred == bytes.size();
    };
    if (request.member_stamp_first) {
      // NEW (P4a): the identity stamp (map page 0) first and synced alone; then every page that is neither in the page-zero region nor a map page
      // is zeroed; then the other maps; page zero last (below). Each page is written exactly once.
      if (!write(1 + reserved, images[0]) || !device.Sync().ok()) return Fail(E::io_failure);
      for (u64 n = count + 1 + reserved; n < total; ++n)
        if (!write(n, scratch)) return Fail(E::io_failure);
      for (u64 i = 1; i < count; ++i)
        if (!write(i + 1 + reserved, images[i])) return Fail(E::io_failure);
    } else {
      for (u64 n = 0; n < total; ++n)
        if (!write(n, scratch)) return Fail(E::io_failure);
      for (u64 i = 0; i < count; ++i)
        if (!write(i + 1 + reserved, images[i])) return Fail(E::io_failure);  // OLD: i + 1
    }
    if (!write(0, *zero_image.bytes) || !device.Sync().ok()) return Fail(E::io_failure);
    for (u64 n = 0; n < total; ++n) {
      const auto io = device.ReadAt(n * size, scratch.data(), scratch.size());
      if (!io.ok() || io.bytes_transferred != scratch.size()) return Fail(E::io_failure);
      if (n <= reserved) {  // OLD: n == 0 (page zero); NEW: the page-zero region's pages
        if (!std::equal(scratch.begin(), scratch.end(), zero_image.bytes->begin() + n * size))
          return Fail(E::readback_mismatch);
      } else if (n <= count + reserved) {  // OLD: n <= count
        if (scratch != images[n - 1 - reserved]) return Fail(E::readback_mismatch);
      } else if (!std::all_of(scratch.begin(), scratch.end(), [](byte value) { return value == 0; })) {
        return Fail(E::readback_mismatch);
      }
    }

    // The retained-image budget covers preparation and this separate actual
    // chain-admission pass; prepared buffers must not remain live across it.
    images.clear();
    zero_image.bytes.reset();
    std::vector<byte>().swap(scratch);
    const auto actual = page::ReadNativeAllocationChainFromOpenDevice(
        device, {b.database_uuid, b.filespace_uuid, b.page_size_profile_uuid}, budget);
    if (!actual.ok()) {
      auto result = Fail(E::allocation_failure);
      result.allocation_error = actual.error;
      return result;
    }
    if (actual.pages.size() != count || actual.state_counts[0] != zero.free_pages ||
        actual.state_counts[2] != count + 1 + reserved)  // OLD: count + 1
      return Fail(E::readback_mismatch);
    NativeFilespaceInitializationResult result;
    result.error = E::none;
    result.receipt = receipt;
    return result;
  } catch (E error) {
    return Fail(error);
  } catch (const std::bad_alloc&) {
    return Fail(E::resource_exhausted);
  } catch (const std::length_error&) {
    return Fail(E::resource_exhausted);
  } catch (...) {
    return Fail(E::io_failure);
  }
}
}  // namespace scratchbird::storage::database
