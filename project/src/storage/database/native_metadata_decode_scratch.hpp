// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "native_metadata_memory.hpp"
#include "native_allocation_map.hpp"
#include "transaction_inventory_page.hpp"
#include "native_filespace_directory.hpp"
#include "database_dirty_manifest.hpp"

namespace scratchbird::storage::database::detail {
using namespace core::platform;
using Image=std::span<const byte>;
using disk::detail::NativeMetadataMemory;
using disk::detail::NativeMetadataHeapMemory;
using disk::detail::ReadNativeMetadataPageZero;
struct NativeMetadataScratch:disk::detail::NativeMetadataScratch {
  using disk::detail::NativeMetadataScratch::NativeMetadataScratch;
  auto Directory(Image raw){
    // OLD: the sealed header's record count; NEW (SBFDIR03): the occupied slots (a free slot is 256 zero bytes), found by a scan.
    std::size_t count=0;
    for(std::size_t i=0,n=page::NativeDirectorySlotsPerPage(raw.size());i<n;++i){const auto at=page::NativeDirectorySlotOffset(i);
      for(std::size_t k=0;k<page::kNativeDirectorySlotBytes;++k)if(raw[at+k]){++count;break;}}
    return page::DecodeNativeFilespaceDirectoryInto(raw,Array<page::NativeFilespaceDirectoryRecord>(count),Array<Uuid>(count));
  }
  auto PageZero(Image raw){return disk::DecodeFilespacePageZeroInto(raw,Array<disk::FilespaceRootReference>(32));}

};
} // namespace scratchbird::storage::database::detail
