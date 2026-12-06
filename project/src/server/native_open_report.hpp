// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "uuid.hpp"
#include <cstdint>
#include <string>

namespace scratchbird::server {
// NEW (filespace catalog P3): one member of the open, as values (never names). `disposition` and `reconcile_class` are the enum names of
// native_filespace_open_plan.hpp / native_filespace_reconcile.hpp; `informational_code` is the stable code of a non-refusing finding.
struct NativeLoopMemberReport {
  core::platform::Uuid filespace_uuid;
  std::string disposition, reconcile_class, informational_code;
  bool has_catalog = false, has_directory = false, supplied = false, is_root = false, is_shadow = false;
  std::uint16_t role = 0, catalog_state = 0, directory_state = 0, stamped_role = 0, stamped_state = 0;
  std::uint32_t page_size_bytes = 0;
  std::uint64_t floor_pages = 0, page_zero_total_pages = 0;
};
}  // namespace scratchbird::server
