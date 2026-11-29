// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_CLI_RESOURCE_SEED_PACK_ROOT. Offline proof that a created native database file carries the text defaults
// (text-defaults slice 1): a hand scan of every byte of every page, independent of the engine's readers (the precedent is
// native_text_defaults_test.cpp ScanBlocks). Header-only; no engine dependency.

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace scratchbird::tests {

// SB_CLI_RESOURCE_SEED_PACK_ROOT: count the catalog blocks (magic "SBCV", schema id at +16, version at +20) of one schema in
// the created file, by a hand scan of every byte of every page, independent of the engine's readers (the precedent is
// native_text_defaults_test.cpp ScanBlocks). 65679 = text charset definition, 65680 = text collation definition,
// 65537 version 3 = the database record that carries the text defaults.
inline std::uint64_t LoadTextProbeLe(const std::vector<unsigned char>& image, std::size_t at, unsigned bytes) {
  std::uint64_t value = 0;
  for (unsigned i = 0; i < bytes; ++i) value |= static_cast<std::uint64_t>(image[at + i]) << (8 * i);
  return value;
}
inline unsigned CountBlocks(const std::filesystem::path& file, std::uint32_t schema, unsigned version = 0,
                          std::size_t kPage = 16384) {
  std::ifstream in(file, std::ios::binary);
  const std::vector<unsigned char> image((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (image.empty() || image.size() % kPage != 0) return 0;  // not whole pages: carries nothing
  unsigned found = 0;
  for (std::size_t page = 0; page + kPage <= image.size(); page += kPage) {
    for (std::size_t at = page; at + 24 <= page + kPage; ++at) {
      if (image[at] != 'S' || image[at + 1] != 'B' || image[at + 2] != 'C' || image[at + 3] != 'V') continue;
      if (LoadTextProbeLe(image, at + 16, 4) != schema) continue;
      const auto total = static_cast<std::size_t>(LoadTextProbeLe(image, at + 8, 4));
      if (total < 24 || at + total > page + kPage) continue;
      if (version != 0 && LoadTextProbeLe(image, at + 20, 4) != version) continue;
      ++found;
    }
  }
  return found;
}
inline bool CarriesTextDefaults(const std::filesystem::path& file, std::size_t page_size = 16384) {
  return CountBlocks(file, 65679, 0, page_size) == 1 && CountBlocks(file, 65680, 0, page_size) == 1 &&
         CountBlocks(file, 65537, 3, page_size) == 1;
}

}  // namespace scratchbird::tests
