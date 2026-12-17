// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include <cstdint>

namespace scratchbird::tests {

// The resource artifact content pages (page type 0x0014) a native create writes for the stored initial resource pack, per page size:
// MEASURED 2026-12-15 on production-created files as the create minimum (proof_r0_capacity --measure) less the pre-pack minimum
// (4096: 22055 - 1369 = 20686; proof_r10_resource_decode reads the extent directly at 131072: 541 content pages + the control pages).
// A test that chooses its own total_pages for a ROOT create adds this; an ADDed member filespace carries no pack and needs none.
inline std::uint64_t NativeResourceContentPages(std::uint32_t page_size) {
  switch (page_size) {
    case 4096: return 20686u;
    case 8192: return 8175u;
    case 16384: return 3719u;
    case 32768: return 1881u;
    case 65536: return 961u;
    case 131072: return 543u;
    default: return 0u;
  }
}

}  // namespace scratchbird::tests
