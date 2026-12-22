// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <string>

namespace scratchbird::cli {

// This is deliberately a one-shot, pre-connection operation.  It has no
// client, parser, listener, manager, or network fields because first-principal
// creation is an embedded engine lifecycle action, not a SQL connection mode.
enum class FirstPrincipalBootstrapPasswordSource {
    kProtectedPrompt,
    kProtectedStdin,
    // SB_CREATE_DATABASE_CONFIG_FILE (owner 2026-12-20): the password is already in hand (the dbcreate conf file's
    // [principal] password, or a line the caller read before handing the create to another process); see supplied_password.
    kSupplied,
};

enum class EmbeddedCreationOwnership {
    kServiceIdentity,
    kCurrentProcess,
};

struct FirstPrincipalBootstrapRequest {
    bool explicit_embedded_mode = false;
    EmbeddedCreationOwnership ownership = EmbeddedCreationOwnership::kServiceIdentity;
    std::string principal_name;
    std::string database_path;
    std::string platform_profile_path;
    std::string policy_seed_pack_root;
    // SEARCH_KEY: SB_CLI_RESOURCE_SEED_PACK_ROOT (text-defaults slice 1). This command stands in for the hosting server
    // (as for the policy pack root above): the native create now provisions the database's text defaults from the
    // server's initial resource seed pack and refuses a create without it (DATABASE.CREATE_RESOURCE_PACK_REQUIRED).
    // --resource-seed-pack-root <dir> sets it; empty selects the server's own default derivation
    // (DeriveBootstrapResourceSeedPackRoot). NEW: a data input of the native create again. OLD (below, Q268 = 1): the
    // option was dropped because it was accepted and unused.
    std::string resource_seed_pack_root;
    // SEARCH_KEY: SB_CLI_NATIVE_BOOTSTRAP_GRAMMAR (owner Q268 = 1, 2026-11-18):
    // --resource-seed-pack-root, --metric-policy-defaults and
    // --metric-policy-families are no longer part of the grammar; the native
    // create has no such inputs. (Was: Q254, accepted and unused:
    // resource_seed_pack_root, metric_policy_defaults_path,
    // metric_policy_families_path, METRIC-BOOTSTRAP-CONFIG-DEFAULTS-001.)
    FirstPrincipalBootstrapPasswordSource password_source =
        FirstPrincipalBootstrapPasswordSource::kProtectedPrompt;
    // SEARCH_KEY: SB_CLI_NATIVE_BOOTSTRAP (owner Q254 = 1, 2026-11-16). The
    // native create's inputs that the legacy bootstrap never had:
    //   --database-name   the database's name, as DATA (default: the file stem)
    //   --language        a catalog language tag (default "en"); the parser-side
    //                     adapter turns it into the catalog_language constant
    //   --total-pages     the file's size in pages, required (owner Q105 = 1)
    //   --service-principal  the internal service principal's name, required.
    //                     Its password is derived inside the engine (owner
    //                     Q267 = 2 / Q274, 2026-11-19) and never returned;
    //                     nothing is read or printed for it. (Was: a second
    //                     protected password; then the receipt's password.)
    std::string database_name;
    std::string language_tag = "en";
    std::uint64_t total_pages = 0;
    std::string service_principal_name;
    // SEARCH_KEY: SB_CREATE_DATABASE_CONFIG_FILE (owner 2026-12-20, round-9 ruling 4).
    //   --page-size N        the page size in bytes (OLD: fixed at 16384; that stays the default)
    //   --create-config F    a dbcreate conf file (src/parsers/shared/create_config/create_database_config.hpp) supplying any
    //                        setting not given on the command line (the two positionals may then be omitted together).
    // Precedence: command line, then the conf file, then the default.
    std::uint32_t page_size = 16384;
    std::string create_config_path;
    // kSupplied only. The caller scrubs it after the call (RunFirstPrincipalBootstrap scrubs its own copy).
    std::string supplied_password;
    // SEARCH_KEY: SB_EMBEDDED_PROCESS_HOST (owner 2026-12-21: SBsql may create AND then open in the same process). When set, it
    // runs the process's engine steps (the embedded process host: memory policy, crypto owner, host probe, emergency reserve)
    // BEFORE the first OpenSSL use of the create, and returns "" when they are in place or the refusal code. The create then uses
    // the process's memory manager as installed and does not configure its own. Unset: the create configures the local engine
    // memory policy itself, as before (a process that will not open the file afterwards in-process).
    std::function<std::string()> process_steps;
};

struct FirstPrincipalBootstrapResult {
    bool ok = false;
    std::string diagnostic_code;
    std::string principal_uuid;
    // SB_CLI_NATIVE_BOOTSTRAP: the native receipt carries no policy generation
    // (stays 0, not printed) and no sysarch role UUID; it does carry the
    // service principal and the construction transaction, reported below.
    std::uint64_t policy_generation = 0;
    bool committed_with_warning = false;
    bool creation_handoff_ready = false;
    std::string database_uuid;
    std::string filespace_uuid;
    std::string service_principal_uuid;
    std::string construction_transaction_uuid;
    // SEARCH_KEY: SB_CLI_MINTED_SERVICE_PASSWORD (owner Q267 = 2, 2026-11-18;
    // Q274, 2026-11-19). The service principal's password is derived inside
    // the engine (database UUID XOR a stored seed, SB_AGENT_PASSWORD_DERIVED)
    // and is never returned: the receipt carries no password and this command
    // prints none; it reports only that the principal was provisioned.
    // (Was: the receipt's 16 bytes, printed once as 32 hex digits.)
    bool service_principal_provisioned = false;
};

struct FirstPrincipalBootstrapParseResult {
    bool ok = false;
    bool help_requested = false;
    FirstPrincipalBootstrapRequest request;
    std::string diagnostic_code;
    std::string safe_message;
};

// Parse only the arguments after the literal `bootstrap` subcommand.  The
// grammar is intentionally closed: it rejects every ordinary connection,
// parser, query, manager, and delegated-authentication option before any
// filesystem or engine action can occur.
FirstPrincipalBootstrapParseResult ParseFirstPrincipalBootstrapArgs(
    int argc, char* const argv[]);

// Local CREATE uses the caller's OS file access by default. An explicit
// platform profile selects the administrator/service-account handoff instead.
// Neither choice authenticates against the database being constructed.
FirstPrincipalBootstrapParseResult ParseEmbeddedDatabaseCreateArgs(
    int argc, char* const argv[]);

// Execute the approved first-principal bootstrap path.  The caller supplies
// streams so command grammar can be tested without attempting OS authority or
// creating a database.  This function obtains the password only from protected
// stdin or a no-echo prompt; it never accepts one from argv or the environment.
FirstPrincipalBootstrapResult RunFirstPrincipalBootstrap(
    const FirstPrincipalBootstrapRequest& request,
    std::istream& input,
    std::ostream& output);

void PrintFirstPrincipalBootstrapUsage(const char* program, std::ostream& output);

// SEARCH_KEY: SB_CLI_RESOURCE_SEED_PACK_ROOT. The resource seed pack root this command uses when --resource-seed-pack-root
// is not given: the server's derivation (src/server/config.cpp, DefaultResourceSeedPackRoot, a command-line client being a
// non-service, current-directory-allowed caller) WITHOUT its environment step. OLD: the order began with the environment
// SCRATCHBIRD_RESOURCE_SEED_PACK_ROOT. NEW: the CLI never reads the environment (the bootstrap surface is not env authority;
// the environment variable is IGNORED here and a test pins that). The order: the packaged layout
// <install-root>/share/scratchbird/resources/seed-packs/initial-resource-pack, the install root being the executable's
// parent when that directory is named `bin` (else the executable's directory), then the current directory as an install
// root; <current-directory>/project/resources/seed-packs/initial-resource-pack; the system locations /usr/share/scratchbird,
// /opt/ScratchBird/share/scratchbird and /opt/scratchbird. Only an existing directory counts; empty when none does.
std::string DeriveBootstrapResourceSeedPackRoot(const std::filesystem::path& executable_path,
                                                const std::filesystem::path& current_directory);

// CLI adapter shared by SBsql and SBsec.  `argv` contains only the tokens after
// `bootstrap`, not the executable name or the subcommand itself.
int RunFirstPrincipalBootstrapCli(
    const char* program,
    int argc,
    char* const argv[],
    std::istream& input,
    std::ostream& output,
    std::ostream& error);

}  // namespace scratchbird::cli
