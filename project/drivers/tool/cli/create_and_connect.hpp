// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "first_principal_bootstrap.hpp"
#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

namespace scratchbird::cli {
// SEARCH_KEY: SB_SBSQL_AFTER_CREATE (owner 2026-12-20, round-9 ruling 2). What `SBsql create` does with the new file AFTER the
// create has written, verified and closed it (the create itself never opens it):
//   server    (default; the behaviour before this ruling) launch a dedicated SBsrv on it and connect over local IPC;
//   embedded  open it in THIS client, embedded, single-user, no SBsrv, and run the SQL session there. The create then runs in
//             a child process: it uses OpenSSL and installs the create's memory policy, and the embedded open must be its
//             process's first OpenSSL user (its process crypto owner) and installs the server's memory policy (measured:
//             CRYPTO.PROFILE.UNAVAILABLE / MEMORY.DEFAULT_MANAGER_ALREADY_INITIALIZED in one process);
//             NEW (SB_EMBEDDED_PROCESS_HOST, owner 2026-12-21): the create runs in THIS process too, under the embedded process
//             host's steps (creation.process_steps, required for `embedded`), which the open that follows shares; no child;
//   none      leave the file on its own, unopened, and exit.
// --after-create=<server|embedded|none>. The server launch options (--start-server, --server-config, --ipc-path,
// --startup-timeout-ms) belong to `server` only; `none` takes no client arguments and no --connect-password-stdin.
enum class AfterCreate { kServer, kEmbedded, kNone };
struct CreateAndConnectRequest {
    AfterCreate after_create = AfterCreate::kServer;
    FirstPrincipalBootstrapRequest creation;
    std::string server_program, server_config, ipc_path;
    std::uint32_t startup_timeout_ms = 30000;
    bool connect_password_stdin = false;
    std::vector<std::string> client_arguments;
};
struct CreateAndConnectParseResult {
    bool ok = false;
    bool help_requested = false;
    std::string diagnostic_code;
    CreateAndConnectRequest request;
};
struct CreateAndConnectResult {
    bool ok = false;
    std::string diagnostic_code;
    FirstPrincipalBootstrapResult creation;
    std::uint64_t server_pid = 0;
};
// The creator returns and releases every database handle before server launch.
// Client arguments are separately validated before any creation is performed.
CreateAndConnectParseResult ParseCreateAndConnectArgs(int, char* const[]);
CreateAndConnectResult RunCreateAndConnect(const CreateAndConnectRequest&,
                                         std::istream&, std::ostream&);
void PrintCreateAndConnectUsage(const char*, std::ostream&);
// Also used by an installer after a successful embedded constructor returns.
// The observation is not authority: the server reopens under its own locks,
// validates the database and supplies its actual identity only after readiness.
CreateAndConnectResult LaunchCreatedDatabaseServer(const CreateAndConnectRequest&,
                                                  FirstPrincipalBootstrapResult);
} // namespace scratchbird::cli
