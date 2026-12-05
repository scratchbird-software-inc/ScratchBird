// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "management_port.hpp"

namespace scratchbird::storage::disk {

namespace {
IoResult PortError() {
  using namespace scratchbird::core::platform;
  IoResult r;
  r.status = Status{StatusCode::platform_required_feature_missing, Severity::error, Subsystem::storage_disk};
  return r;
}
IoResult PortOk() {
  using namespace scratchbird::core::platform;
  IoResult r;
  r.status = Status{StatusCode::ok, Severity::info, Subsystem::storage_disk};
  return r;
}
BoundedIoResult Refusal(BoundedIoOperation op, BoundedIoError error, u64 offset, std::size_t bytes) {
  BoundedIoResult r;
  r.operation = op;
  r.error = error;
  r.offset = offset;
  r.requested_bytes = bytes;
  return r;
}
}  // namespace

ManagementPort::~ManagementPort() {
  if (is_open()) (void)Close();
}

IoResult ManagementPort::Open(const FileDevice& owner, u32 page_size_bytes, u64 published_total_pages) {
  if (is_open() || !page_size_bytes) {
    return PortError();
  }
  auto opened = device_.OpenManagementDuplicate(owner);
  if (!opened.ok()) return opened;
  sink_.emplace(device_);
  owner_thread_ = std::this_thread::get_id();
  page_size_ = page_size_bytes;
  published_total_pages_.store(published_total_pages, std::memory_order_release);
  permit_count_ = 0;
  open_.store(true, std::memory_order_release);
  return opened;
}

IoResult ManagementPort::Open(const std::shared_ptr<RouteOwnershipLease>& owner_lease, std::string database_path, u32 page_size_bytes,
                              u64 published_total_pages) {
  if (is_open() || !page_size_bytes) {
    return PortError();
  }
  auto opened = device_.OpenManagementDuplicateFromLease(owner_lease, std::move(database_path));
  if (!opened.ok()) return opened;
  sink_.emplace(device_);
  owner_thread_ = std::this_thread::get_id();
  page_size_ = page_size_bytes;
  published_total_pages_.store(published_total_pages, std::memory_order_release);
  permit_count_ = 0;
  open_.store(true, std::memory_order_release);
  return opened;
}

IoResult ManagementPort::Close() {
  open_.store(false, std::memory_order_release);
  sink_.reset();  // the sink's batch first, then its device
  return device_.is_open() ? device_.Close() : PortOk();
}

void ManagementPort::SetPublishedTotalPages(u64 pages) noexcept {
  u64 current = published_total_pages_.load(std::memory_order_relaxed);
  while (pages > current && !published_total_pages_.compare_exchange_weak(current, pages, std::memory_order_acq_rel)) {}
}

bool ManagementPort::PermitPublicationWrite(u64 offset, u64 length) noexcept {
  std::lock_guard lock(permit_mutex_);
  if (permit_count_ == permits_.size() || !length) return false;
  permits_[permit_count_++] = {offset, length};
  return true;
}

void ManagementPort::ClearPublicationPermits() noexcept {
  std::lock_guard lock(permit_mutex_);
  permit_count_ = 0;
}

bool ManagementPort::AddWriteScope(const ManagementWriteScope* scope) noexcept {
  std::lock_guard lock(permit_mutex_);
  if (!scope || scope_count_ >= kMaxScopes) return false;
  scopes_[scope_count_++] = scope;
  return true;
}
void ManagementPort::ClearWriteScopes() noexcept {
  std::lock_guard lock(permit_mutex_);
  scope_count_ = 0;
}

bool ManagementPort::PermittedLocked(u64 offset, u64 length) const noexcept {
  for (std::size_t i = 0; i < scope_count_; ++i)
    if (scopes_[i]->PermitsWrite(offset, length)) return true;
  for (std::size_t i = 0; i < permit_count_; ++i) {
    const auto [o, l] = permits_[i];
    if (offset >= o && length <= l && offset - o <= l - length) return true;
  }
  return false;
}

BoundedIoResult ManagementPort::WriteAt(u64 offset, std::span<const byte> bytes) {
  if (!is_open()) return Refusal(BoundedIoOperation::write, BoundedIoError::port_closed, offset, bytes.size());
  if (!OnOwnerThread()) {
    refused_wrong_thread_.fetch_add(1, std::memory_order_relaxed);
    return Refusal(BoundedIoOperation::write, BoundedIoError::port_wrong_thread, offset, bytes.size());
  }
  const u64 published_bytes = published_total_pages() * page_size_;  // published_total_pages is page-zero total: bytes below are read by everyone
  bool allowed = offset >= published_bytes;
  if (!allowed) {
    std::lock_guard lock(permit_mutex_);
    allowed = PermittedLocked(offset, bytes.size());
  }
  if (!allowed) {
    refused_range_.fetch_add(1, std::memory_order_relaxed);
    last_refused_offset_.store(offset, std::memory_order_relaxed);
    last_refused_length_.store(bytes.size(), std::memory_order_relaxed);
    return Refusal(BoundedIoOperation::write, BoundedIoError::port_range_refused, offset, bytes.size());
  }
  writes_.fetch_add(1, std::memory_order_relaxed);
  return sink_->WriteAt(offset, bytes);
}

BoundedIoResult ManagementPort::ReadAt(u64 offset, std::span<byte> bytes) {
  if (!is_open()) return Refusal(BoundedIoOperation::read, BoundedIoError::port_closed, offset, bytes.size());
  if (!OnOwnerThread()) {
    refused_wrong_thread_.fetch_add(1, std::memory_order_relaxed);
    return Refusal(BoundedIoOperation::read, BoundedIoError::port_wrong_thread, offset, bytes.size());
  }
  return sink_->ReadAt(offset, bytes);
}

BoundedIoResult ManagementPort::Sync() {
  if (!is_open()) return Refusal(BoundedIoOperation::sync, BoundedIoError::port_closed, 0, 0);
  if (!OnOwnerThread()) {
    refused_wrong_thread_.fetch_add(1, std::memory_order_relaxed);
    return Refusal(BoundedIoOperation::sync, BoundedIoError::port_wrong_thread, 0, 0);
  }
  return sink_->Sync();
}

CarefulExtendResult ManagementPort::ExtendTo(u64 new_size_bytes, CarefulExtendReservation reservation) noexcept {
  if (!OnOwnerThread()) {
    refused_wrong_thread_.fetch_add(1, std::memory_order_relaxed);
    CarefulExtendResult r;
    r.error = CarefulExtendError::port_wrong_thread;
    return r;
  }
  return sink_->ExtendTo(new_size_bytes, reservation);
}

CarefulSizeResult ManagementPort::ObserveSize() noexcept {
  if (!OnOwnerThread()) {
    refused_wrong_thread_.fetch_add(1, std::memory_order_relaxed);
    return {};
  }
  return sink_->ObserveSize();
}

CarefulTruncateResult ManagementPort::TruncateTo(u64 new_size_bytes) noexcept {
  CarefulTruncateResult r;
  if (!OnOwnerThread()) {
    refused_wrong_thread_.fetch_add(1, std::memory_order_relaxed);
    r.error = CarefulTruncateError::port_wrong_thread;
    return r;
  }
  if (new_size_bytes < published_total_pages() * page_size_) {
    r.error = CarefulTruncateError::port_below_published;
    return r;
  }
  return sink_->TruncateTo(new_size_bytes);
}

}  // namespace scratchbird::storage::disk
