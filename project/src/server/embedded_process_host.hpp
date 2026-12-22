// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_EMBEDDED_PROCESS_HOST (owner 2026-12-21).
//
// Owner direction 2026-12-21: SBsql needs no running database. It may create a database file without opening it, create AND
// then open it in the SAME process, and hold SEVERAL embedded database files open at once, each single-user and read-write.
// SBsrv is unchanged: one database per process, its own process bootstrap, it exits when its database closes.
//
// The server's process steps (BootstrapServerProcess: memory policy and default memory manager, the process crypto owner,
// the host probe, the bootstrap emergency reserve) can run ONCE per process: the default memory manager accepts one policy,
// the crypto owner must be the first OpenSSL user and its close runs OPENSSL_cleanup, which cannot be undone in the process.
// This host runs them once, for every embedded engine user of the process (each embedded open and each standalone create),
// and keeps them for the life of the process (or until Shutdown). What stays per database is everything the open builds:
// the hosted open, its database loop, L5 and its agents, FCMA/PAMA, the startup write gate, and the database's memory
// envelope (a child budget under the one process budget; retired when that database closes).
//
// SBsrv does NOT use this host: its main constructs its own crypto owner and calls BootstrapServerProcess, as before.

#pragma once

#include "config.hpp"
#include "diagnostics.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

namespace scratchbird::server {
class ServerProcessCryptoOwner;

// At most this many databases open at once through one embedded process host (one crypto delegate per database loop).
inline constexpr std::size_t kEmbeddedProcessHostMaxDatabases = 16;

struct EmbeddedProcessHostAcquireResult {
  bool ok = false;
  // Non-null when ok: the process crypto owner every hosted open of this process uses. Owned by the host.
  ServerProcessCryptoOwner* crypto = nullptr;
  // true when this call ran the process steps (the first user of the process).
  bool bootstrapped_now = false;
  // On refusal: the refusal (codes below, or the process steps' own codes repeated). On success: the process steps'
  // degraded-policy warnings, on the call that ran them only.
  std::vector<ServerDiagnostic> diagnostics;
};

// Process-wide. The thread that makes the first Acquire constructs and starts the crypto owner (it is thread-affine) and is the
// only thread that may Shutdown. Every other thread that Acquires is admitted as an OPENER of the crypto owner for as long as it
// holds an Acquire (ServerProcessCryptoOwner::AdmitOpenerThread): SBsql's embedded connection runs on its own thread, after a
// create on the main thread. Release must be called on the thread that Acquired (it names that thread).
//
// Acquire: the first call runs the process steps with `config`'s memory policy; later calls share them. A later caller whose
// memory policy differs from the one installed is refused (EMBEDDED.PROCESS_HOST_MEMORY_POLICY_MISMATCH): the process has
// one memory policy, and a silent substitution would make that caller's accounting untrue. A failed first bootstrap is
// final for the process: later calls get the same diagnostics again (the crypto owner cannot start twice). Each successful
// Acquire must be matched by one Release. Acquire after Shutdown is UNDEFINED (see Shutdown): the code still checks for it and
// would answer EMBEDDED.PROCESS_HOST_SHUT_DOWN, but building that diagnostic draws an OpenSSL occurrence UUID after
// OPENSSL_cleanup (measured round 11: it crashed in RAND_bytes). OLD text promised that refusal; it cannot be delivered.
EmbeddedProcessHostAcquireResult AcquireEmbeddedProcessHost(const ServerBootstrapConfig& config);
void ReleaseEmbeddedProcessHost(std::thread::id acquirer = std::this_thread::get_id()) noexcept;

// Ends the process steps (crypto owner close, OPENSSL_cleanup, reserve release). Refused (false, with the code in `code`)
// while any user holds an Acquire (EMBEDDED.PROCESS_HOST_IN_USE) or any database loop is still delegated, or from another
// thread. A process that never calls it keeps the steps until exit (the owner is not destroyed at exit: an unordered
// static destructor could run OPENSSL_cleanup under a still-running database). Idempotent once it succeeded.
// It is TERMINAL for the engine in this process: OPENSSL_cleanup cannot be undone, and every later engine call -- including
// building the EMBEDDED.PROCESS_HOST_SHUT_DOWN refusal itself, whose diagnostic occurrence UUID is drawn from OpenSSL --
// would touch a cleaned-up OpenSSL (measured round 11: a post-shutdown Acquire crashed in RAND_bytes). Call it only as the
// last engine act before the process exits; sb_isql does not call it (the steps live until exit).
bool ShutdownEmbeddedProcessHost(std::string* code = nullptr) noexcept;

// Observation for tests and diagnostics.
struct EmbeddedProcessHostState {
  bool bootstrapped = false;
  bool failed = false;
  bool shut_down = false;
  std::size_t users = 0;
  std::size_t delegated_database_loops = 0;
  std::uint64_t process_hard_limit_bytes = 0;
  // The grant ledger (interim, inside the process crypto owner, until MGMA owns it): the process budget's reserved bytes, the
  // process-only crypto provider reservation, and one entry per database budget present.
  // "reserved" here is every byte charged to the budget: reservations still pending plus reservations committed (active).
  std::uint64_t process_reserved_bytes = 0;
  std::uint64_t process_crypto_reserved_bytes = 0;
  struct Database {
    std::array<std::uint8_t, 16> database_uuid{};
    std::uint64_t hard_limit_bytes = 0;
    std::uint64_t reserved_bytes = 0;
  };
  std::vector<Database> databases;
};
EmbeddedProcessHostState ObserveEmbeddedProcessHost() noexcept;

}  // namespace scratchbird::server
