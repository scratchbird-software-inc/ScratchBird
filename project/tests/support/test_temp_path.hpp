// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace scratchbird::tests {

// SB_TEST_TEMP_PATH (ctest tmp hygiene): the one way for a test to name a STABLE
// fixed leaf under the platform temp directory instead of spelling an absolute
// temp-root literal. std::filesystem::temp_directory_path() honours TMPDIR, which
// cmake/CTestPolicy.cmake points at the on-disk SB_CTEST_TMPDIR for every test, so
// the fixture does not land on the RAM-backed tmpfs. The same leaf yields the same
// path every call (use ScratchAvailabilityDatabasePath instead when a unique path
// per process is wanted, and OwnedTempDirectory for a private directory). The leaf
// is joined verbatim: it is a plain file or directory name, or an mkdtemp template
// such as "name.XXXXXX". Creates and removes nothing; the caller keeps the lifecycle.
inline std::string TestTempPath(std::string_view leaf) {
  return (std::filesystem::temp_directory_path() / std::string(leaf)).string();
}

}  // namespace scratchbird::tests
