// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_SERVER_PRODUCT_MAIN

#include "cli.hpp"
#include "diagnostics.hpp"
#include "engine_host.hpp"
#include "ipc_server.hpp"
#include "product_identity.hpp"
#include "server_daemon_lifecycle.hpp"
#include "startup.hpp"
#include "startup_trace.hpp"
#include "startup_notification.hpp"
#include "process_crypto_owner.hpp"
#include "standalone_shutdown_deadline.hpp"
#include "windows_service_runtime.hpp"

#include <iostream>
#include <algorithm>
#include <string>
#include <vector>
#include <optional>
#include <stdexcept>

namespace {

int EmitDiagnostics(const std::vector<scratchbird::server::ServerDiagnostic>& diagnostics) {
  for (const auto& diagnostic : diagnostics) {
    std::cerr << scratchbird::server::ToMessageVectorJsonLine(diagnostic) << '\n';
  }
  return diagnostics.empty() ? 0 : 2;
}

int RunServerProduct(
    const scratchbird::server::ServerCliOptions& options,
    const scratchbird::server::ParserServerIpcLifecycleCallbacks& ipc_callbacks = {}) {
  scratchbird::server::StartupNotification startup_notification;
  if (options.startup_notify_fd >= 0 && !startup_notification.Adopt(options.startup_notify_fd)) {
    std::cerr << "SERVER.STARTUP.NOTIFICATION_CHANNEL_INVALID\n";
    return 2;
  }
  if (options.help) {
    std::cout << scratchbird::server::ServerHelpText();
    return 0;
  }

  if (options.version) {
    std::cout << scratchbird::server::ProductVersionLine() << '\n';
    return 0;
  }

  // The deadline also outlives provider cleanup. Crypto custody precedes every
  // hosted owner and is destroyed only after all engine/worker/context teardown.
  std::optional<scratchbird::server::StandaloneShutdownDeadline> shutdown_deadline;
#if !defined(_WIN32)
  scratchbird::server::ServerProcessCryptoOwner crypto;
  struct CryptoShutdownArm {
    ~CryptoShutdownArm() {scratchbird::server::RequestParserServerStop();}
  } crypto_shutdown_arm;
  auto selected_config=scratchbird::server::ResolveServerBootstrapConfig(options);
  if(selected_config.ok())shutdown_deadline.emplace(
      selected_config.config.shutdown_drain_timeout_ms,
      scratchbird::server::ParserServerStopRequested);
  const auto startup = scratchbird::server::RunServerStartup(std::move(selected_config),crypto);
#else
  // Preserve the existing SCM provider lifecycle. Its dispatcher outlives the
  // worker, so a worker-local terminal global cleanup would invalidate later
  // dispatcher diagnostics. The Linux exclusive host does not own that cohort.
  const auto startup = scratchbird::server::RunServerStartup(options);
#endif
  if (!startup.stdout_text.empty()) {
    std::cout << startup.stdout_text;
  }
  scratchbird::server::TraceServerStartupPhase(startup.effective_config,
      "configuration",startup.exit_code==0?"accepted":"refused");
  if (!scratchbird::server::WriteServerStartupDiagnostics(startup, std::cerr)) return 2;
  if (startup.exit_code != 0 ||
      startup.effective_config.mode == scratchbird::server::ServerMode::kValidationOnly) {
    return startup.exit_code;
  }
  // Declared before engine/IPC owners: it outlives their actual destruction.
#if defined(_WIN32)
  shutdown_deadline.emplace(
      startup.effective_config.shutdown_drain_timeout_ms,
      scratchbird::server::ParserServerStopRequested);
#endif
  scratchbird::server::TraceServerStartupPhase(startup.effective_config,"database_open","requested");
  const auto engine_host =
      scratchbird::server::StartHostedEngine(startup.effective_config,
                                            scratchbird::server::RequestParserServerStop,
#if !defined(_WIN32)
                                            // SEARCH_KEY: SERVER_NATIVE_HOSTED_RUNTIME_INTEGRATION
                                            // Decision 2b: only the server
                                            // path supplies the owner. OLD:
                                            // "The embedded client passes none
                                            // and so never acquires this
                                            // runtime." NEW (owner 2026-12-14,
                                            // SB_EMBEDDED_RUNS_SERVER_STARTUP):
                                            // the SBsql embedded client owns
                                            // its own process owner and runs
                                            // these same steps; other
                                            // embedders still pass none.
                                            &crypto
#else
                                            nullptr
#endif
                                            );
  scratchbird::server::TraceServerStartupPhase(startup.effective_config,"database_open",
      engine_host.diagnostics.empty()?"accepted":"refused");
  struct ShutdownArm {
    ~ShutdownArm() { scratchbird::server::RequestParserServerStop(); }
  } shutdown_arm;
  if (!engine_host.diagnostics.empty()) {
    EmitDiagnostics(engine_host.diagnostics);
    return 2;
  }
  const auto daemon_lifecycle = scratchbird::server::EvaluateServerDaemonLifecycle(
      startup.effective_config, startup.lifecycle_artifacts, engine_host.state);
  if (!daemon_lifecycle.diagnostics.empty()) {
    EmitDiagnostics(daemon_lifecycle.diagnostics);
    return 2;
  }
  if (startup.exit_code == 0 && startup.serving_requested) {
    std::cout.flush();
    scratchbird::server::ServerIpcEndpointOwner owner(engine_host.state);
    scratchbird::server::ServerIpcEndpointResult ipc;
    try {
      auto callbacks = ipc_callbacks;
      const auto external_ready = callbacks.on_ready;
      callbacks.on_ready = [&] {
        if (external_ready) external_ready();
        if (options.startup_notify_fd >= 0 &&
            (engine_host.state.databases.size() != 1 ||
             !startup_notification.Send(engine_host.state.databases.front().database_uuid))) {
          throw std::runtime_error("SERVER.STARTUP.NOTIFICATION_FAILED");
        }
      };
      ipc = scratchbird::server::RunParserServerIpcEndpoint(
          startup.effective_config, startup.lifecycle_artifacts, owner, callbacks);
    } catch (...) {
      if (!owner.first_failure) owner.first_failure = std::current_exception();
      ipc.exit_code = 2;
    }
    scratchbird::server::RequestParserServerStop();
    // On persistent failure the independent deadline exits without destroying
    // this cohort. Embedded callers instead keep their own owner for retry.
    auto retry_delay = std::chrono::milliseconds(10);
    bool drain_failure_reported = false;
    for (;;) {
      try {
        const auto drained = scratchbird::server::DrainServerIpcEndpoint(owner);
        if (drained.complete) break;
        if (!drain_failure_reported) {
          EmitDiagnostics(drained.diagnostics);
          drain_failure_reported = true;
        }
      } catch (...) {
        if (!owner.first_failure) owner.first_failure = std::current_exception();
      }
      ipc.exit_code = 2;
      std::this_thread::sleep_for(retry_delay);
      retry_delay = std::min(retry_delay * 2, std::chrono::milliseconds(250));
    }
    scratchbird::server::TraceServerStartupPhase(startup.effective_config,"server_exit",
        ipc.exit_code==0&&!owner.first_failure?"complete":"failed");
    if (!ipc.diagnostics.empty()) EmitDiagnostics(ipc.diagnostics);
    if (owner.first_failure) ipc.exit_code = 2;
    return ipc.exit_code;
  }
  return startup.exit_code;
}

}  // namespace

int main(int argc, char** argv) try {
  const auto parse = [&] {
    scratchbird::server::BootstrapDiagnosticScope diagnostics;
    return scratchbird::server::ParseServerCli(argc, argv);
  }();
  if (!parse.ok()) {
    return EmitDiagnostics(parse.diagnostics);
  }

  scratchbird::server::ResetParserServerStopRequest();
#if defined(_WIN32)
  if (parse.options.service) {
    const auto service = scratchbird::server::DispatchWindowsServerService(
        [&options = parse.options](
            const scratchbird::server::WindowsServiceWorkerCallbacks& callbacks) {
          scratchbird::server::ParserServerIpcLifecycleCallbacks ipc_callbacks;
          ipc_callbacks.on_ready = callbacks.report_ready;
          ipc_callbacks.on_stopping = callbacks.report_stopping;
          return RunServerProduct(options, ipc_callbacks);
        });
    if (!service.diagnostics.empty()) {
      EmitDiagnostics(service.diagnostics);
    }
    return service.exit_code;
  }
#endif
  return RunServerProduct(parse.options);
} catch(const scratchbird::server::BootstrapDiagnosticIdentityFailure& failure) {
  (void)scratchbird::server::WriteBootstrapDiagnosticFailureStatus(2,failure.error());
  return 2;
}
