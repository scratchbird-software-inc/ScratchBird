// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_SERVER_CONFIG_LIFECYCLE_STARTUP

#pragma once

#include "cli.hpp"
#include "config.hpp"
#include "diagnostics.hpp"
#include "lifecycle.hpp"
#include "memory_pressure_response.hpp"

#include <string>
#include <iosfwd>
#include <memory>
#include <vector>

namespace scratchbird::server {
class ServerProcessCryptoOwner;

struct ServerStartupResult {
  int exit_code = 0;
  std::string stdout_text;
  std::vector<ServerDiagnostic> diagnostics;
  ServerBootstrapConfig effective_config;
  ServerLifecycleArtifacts lifecycle_artifacts;
  bool serving_requested = false;
  // Main keeps this owner alive until hosted-engine and worker teardown. It
  // is bootstrap backing, not final database/cluster policy activation.
  std::unique_ptr<scratchbird::core::memory::EmergencyMemoryReserve> emergency_reserve;
};

// SEARCH_KEY: SB_PROCESS_BOOTSTRAP_SHARED (owner 2026-12-14). The server's process steps before its database opens (memory policy,
// default memory manager, the process crypto owner's Start when `crypto` is given, the host platform probe when asked, the bootstrap
// emergency reserve). SBsrv's startup and the embedded SBsql open both run this one function. The caller keeps `emergency_reserve` (and
// the crypto owner) alive until every hosted engine and agent owner is gone. exit_code 0 = admitted; `diagnostics` then holds warnings only.
struct ServerProcessBootstrapResult {
  int exit_code = 2;
  std::vector<ServerDiagnostic> diagnostics;
  std::unique_ptr<scratchbird::core::memory::EmergencyMemoryReserve> emergency_reserve;
  bool ok() const { return exit_code == 0; }
};
ServerProcessBootstrapResult BootstrapServerProcess(const ServerBootstrapConfig& config, ServerProcessCryptoOwner* crypto,
                                                    bool probe_host_platform);

ServerStartupResult RunServerStartup(const ServerCliOptions& cli);
// Exclusive process host, not an embedded caller's global provider lifecycle.
ServerStartupResult RunServerStartup(const ServerCliOptions& cli,ServerProcessCryptoOwner&);
// Consume the already resolved owning configuration. Allows the exclusive
// host to install its watchdog before any fallible provider/startup work.
ServerStartupResult RunServerStartup(ServerConfigLoadResult,ServerProcessCryptoOwner&);
ServerStartupResult RunServerStartup(const ServerCliOptions& cli,
                                    const ServerConfigResolutionContext& context);
// False forbids ordinary admission: serialization, write and flush must all
// succeed. This is channel delivery evidence, not operator acknowledgement.
bool WriteServerStartupDiagnostics(const ServerStartupResult& startup,
                                   std::ostream& channel) noexcept;

}  // namespace scratchbird::server
