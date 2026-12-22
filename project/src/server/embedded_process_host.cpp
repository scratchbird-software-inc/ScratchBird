// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_EMBEDDED_PROCESS_HOST (owner 2026-12-21). See the header.

#include "embedded_process_host.hpp"

#include "process_crypto_owner.hpp"
#include "startup.hpp"

#include "memory.hpp"

#include <algorithm>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace scratchbird::server {
namespace {

// Deliberately never destroyed by a static destructor (see ShutdownEmbeddedProcessHost in the header).
struct ProcessHost {
  std::mutex mutex;
  std::thread::id owner_thread{};
  bool bootstrapped = false;
  bool failed = false;
  bool shut_down = false;
  std::size_t users = 0;
  std::vector<ServerDiagnostic> failure;
  std::uint64_t openssl_budget_bytes = 0;
  std::uint64_t process_hard_limit_bytes = 0;
  std::unique_ptr<ServerProcessCryptoOwner> crypto;
  std::unique_ptr<scratchbird::core::memory::EmergencyMemoryReserve> reserve;
};

// Process lifetime, never destroyed: an unordered static destructor at exit could close the crypto owner (OPENSSL_cleanup)
// under a database loop that is still running. The union's empty destructor leaves the host alive to the end of the process.
// OLD: `static ProcessHost* host = new ProcessHost();` -- a direct heap new, which ceic_021_memory_source_gate refuses; the
// union keeps the same never-destroyed lifetime in static storage, without a heap allocation.
union HostStorage {
  ProcessHost host;
  HostStorage() : host() {}
  ~HostStorage() {}
};

ProcessHost& Host() {
  static HostStorage storage;
  return storage.host;
}

ServerDiagnostic HostDiagnostic(std::string code, std::string message, std::vector<ServerDiagnosticField> fields = {}) {
  ServerDiagnostic d{code, code, ServerDiagnosticSeverity::kError, std::move(message), std::move(fields)};
  return d;
}

}  // namespace

EmbeddedProcessHostAcquireResult AcquireEmbeddedProcessHost(const ServerBootstrapConfig& config) {
  EmbeddedProcessHostAcquireResult out;
  auto& host = Host();
  std::lock_guard<std::mutex> lock(host.mutex);
  const auto me = std::this_thread::get_id();
  if (host.shut_down) {
    out.diagnostics.push_back(HostDiagnostic("EMBEDDED.PROCESS_HOST_SHUT_DOWN",
                                             "The embedded process host was shut down; this process cannot run its process steps again."));
    return out;
  }
  if (host.failed) {
    out.diagnostics = host.failure;  // final for the process: the crypto owner cannot start twice
    return out;
  }
  if (!host.bootstrapped) {
    host.owner_thread = me;
    host.crypto = std::make_unique<ServerProcessCryptoOwner>(kEmbeddedProcessHostMaxDatabases);
    auto process = BootstrapServerProcess(config, host.crypto.get(), true);
    if (!process.ok()) {
      host.failed = true;
      host.failure = process.diagnostics;
      out.diagnostics = std::move(process.diagnostics);
      // The crypto owner may have been started; it is kept (never closed) like a successful one, because OpenSSL may
      // already hold its memory functions. Nothing else in the process can use it.
      return out;
    }
    host.reserve = std::move(process.emergency_reserve);
    host.openssl_budget_bytes = config.memory_openssl_budget_bytes;
    const auto policy = ResolveServerMemoryAllocationPolicy(config);
    host.process_hard_limit_bytes = policy.ok() ? policy.effective_hard_limit_bytes : 0;
    host.bootstrapped = true;
    out.bootstrapped_now = true;
    out.diagnostics = std::move(process.diagnostics);  // warnings only
  } else {
    // A later user: the process has ONE memory policy. The default manager itself decides equivalence (it accepts a second
    // configuration only when equivalent), and the crypto provider budget must be the one installed.
    auto policy = ResolveServerMemoryAllocationPolicy(config);
    bool same = policy.ok() && config.memory_openssl_budget_bytes == host.openssl_budget_bytes;
    std::string detail = policy.ok() ? (same ? "" : "openssl_budget_bytes") : "policy_unresolved";
    if (same) {
      const auto again = scratchbird::core::memory::ConfigureDefaultMemoryManager(policy.policy, config.memory_policy_provenance);
      if (!again.ok()) {
        same = false;
        detail = again.diagnostic.diagnostic_code;
      }
    }
    if (!same) {
      out.diagnostics.push_back(HostDiagnostic("EMBEDDED.PROCESS_HOST_MEMORY_POLICY_MISMATCH",
                                               "This process already runs with a different memory policy.",
                                               {{"reason", detail}}));
      return out;
    }
  }
  // A thread other than the owner is admitted as an opener while it holds an Acquire.
  if (me != host.owner_thread && !host.crypto->AdmitOpenerThread(me)) {
    out.diagnostics.push_back(HostDiagnostic("EMBEDDED.PROCESS_HOST_OPENER_LIMIT",
                                             "No more threads of this process can open embedded databases.",
                                             {{"max_threads", std::to_string(kEmbeddedProcessHostMaxDatabases)}}));
    return out;
  }
  ++host.users;
  out.ok = true;
  out.crypto = host.crypto.get();
  return out;
}

void ReleaseEmbeddedProcessHost(std::thread::id acquirer) noexcept {
  auto& host = Host();
  try {
    std::lock_guard<std::mutex> lock(host.mutex);
    if (host.users > 0) --host.users;
    if (host.crypto && acquirer != host.owner_thread) host.crypto->RetireOpenerThread(acquirer);
  } catch (...) {
  }
}

bool ShutdownEmbeddedProcessHost(std::string* code) noexcept {
  auto& host = Host();
  const auto refuse = [&](const char* c) {
    if (code != nullptr) *code = c;
    return false;
  };
  try {
    std::lock_guard<std::mutex> lock(host.mutex);
    if (host.shut_down || !host.bootstrapped) {
      if (!host.bootstrapped) host.shut_down = !host.failed;  // nothing ran: later Acquires are refused as shut down
      return true;
    }
    if (host.owner_thread != std::this_thread::get_id()) return refuse("EMBEDDED.PROCESS_HOST_WRONG_THREAD");
    if (host.users != 0 || host.crypto->NativeDelegateCount() != 0) return refuse("EMBEDDED.PROCESS_HOST_IN_USE");
    host.reserve.reset();
    if (!host.crypto->CloseAfterUserDrain().ok()) return refuse("EMBEDDED.PROCESS_HOST_CLOSE_REFUSED");
    host.crypto.reset();
    host.shut_down = true;
    return true;
  } catch (...) {
    return refuse("EMBEDDED.PROCESS_HOST_CLOSE_REFUSED");
  }
}

EmbeddedProcessHostState ObserveEmbeddedProcessHost() noexcept {
  EmbeddedProcessHostState s;
  auto& host = Host();
  try {
    std::lock_guard<std::mutex> lock(host.mutex);
    s.bootstrapped = host.bootstrapped;
    s.failed = host.failed;
    s.shut_down = host.shut_down;
    s.users = host.users;
    s.delegated_database_loops = host.crypto ? host.crypto->NativeDelegateCount() : 0;
    s.process_hard_limit_bytes = host.process_hard_limit_bytes;
    if (host.crypto) {
      const auto ledger = host.crypto->NativeMemoryLedgerSnapshot();
      s.process_crypto_reserved_bytes = host.crypto->ProcessCryptoReservationBytes();
      for (const auto& scope : ledger.scopes) {
        if (scope.kind == scratchbird::core::memory::HierarchicalMemoryScopeKind::process) {
          s.process_reserved_bytes = scope.reserved_bytes + scope.active_bytes;  // charged: reserved, plus reserved-and-committed
        } else if (scope.kind == scratchbird::core::memory::HierarchicalMemoryScopeKind::database) {
          EmbeddedProcessHostState::Database d;
          std::copy(scope.binary_scope_uuid.begin(), scope.binary_scope_uuid.end(), d.database_uuid.begin());
          d.hard_limit_bytes = scope.hard_limit_bytes;
          d.reserved_bytes = scope.reserved_bytes + scope.active_bytes;
          s.databases.push_back(d);
        }
      }
    }
  } catch (...) {
  }
  return s;
}

}  // namespace scratchbird::server
