// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once
#include "native_resource_content_extent.hpp"

// SEARCH_KEY: SB_NATIVE_CREATE_TEST_FIXTURE (owner Q256 = 1, 2026-11-16 legacy
// cut). The one native create shared by the test fixtures and seeders. It goes
// through the production native create (EngineCreateLifecycle, native format),
// so the fixture can never build a file the engine would not build. The test
// stands in for the hosting server: it supplies the server's policy pack root
// on the context (Q104 = 2), and the caller's security context. The engine
// mints every identity (database, filespace, principals); a caller-chosen
// database identity is not honoured (native create has no such input).
//
// Inputs native create needs and the legacy fixtures never gave: the database
// name (data), its language constant, total_pages (no default, Q105 = 1), and
// an internal service principal (its password is derived inside the engine
// from the database UUID and a seed the create stores, owner Q267 = 2 /
// Q274, 2026-11-19; was: a credential verifier supplied here, then the
// receipt's password). Legacy inputs with no native counterpart are not
// passed: resource seed pack, metric policy files.

#include "lifecycle/engine_lifecycle_api.hpp"
#include "catalog_language.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace scratchbird::tests {

// SB_NATIVE_TEXT_DEFAULTS (text-defaults slice 1): the server's own initial resource seed pack, from which the create provisions the
// database's text default. The test stands in for the hosting server here too: it supplies the server's resource pack root on the
// context (the native create refuses a create without it). tests/support -> project root.
inline std::string DefaultNativeFixtureResourcePackRoot() {
  return (std::filesystem::path(__FILE__).lexically_normal().parent_path().parent_path().parent_path() /
          "resources/seed-packs/initial-resource-pack")
      .string();
}

inline std::string DefaultNativeFixturePolicyPackRoot() {
#ifdef SB_DEFAULT_POLICY_PACK_ROOT
  return SB_DEFAULT_POLICY_PACK_ROOT;
#else
  // tests/support/<this file> -> project root, as ConfigureCredentialedFixtureBootstrap.
  return (std::filesystem::path(__FILE__).lexically_normal().parent_path().parent_path().parent_path() /
          "resources/policy-packs/default-local-password")
      .string();
#endif
}

// A verifier the fixtures already use (engine_statement_fixture.hpp), for the
// bootstrap principal. (Was: also the service principal's default; Q267 = 2.)
inline constexpr std::string_view kNativeFixtureCredentialFingerprint =
    "local-password-pbkdf2-sha256:v1:iterations=600000:"
    "salt=0123456789abcdef0123456789abcdef:"
    "verifier=58a793aad0bd6840ad8d92f6627a23f6142c4ce58210c5f135ea3e2134d43142";

struct NativeFixtureCreateRequest {
  std::filesystem::path path;
  std::string database_name = "fixture_database";
  core::platform::Uuid language = core::catalog::kCatalogLanguage_en;
  std::uint32_t page_size = 16384;
  std::uint64_t total_pages = 0;  // 0: NativeFixtureDefaultTotalPages(page_size) (the native tests' sizes)
  std::string bootstrap_principal_name = "fixture_owner";
  std::string bootstrap_credential_fingerprint = std::string(kNativeFixtureCredentialFingerprint);
  std::string service_principal_name = "fixture_service";
  std::string policy_seed_pack_root = DefaultNativeFixturePolicyPackRoot();
  std::string resource_seed_pack_root = DefaultNativeFixtureResourcePackRoot();  // SB_NATIVE_TEXT_DEFAULTS; empty: the create is refused
};

struct NativeFixtureCreateResult {
  bool ok = false;
  engine::internal_api::EngineCreateLifecycleResult api;
  core::platform::Uuid database_uuid{};
  core::platform::Uuid filespace_uuid{};
  core::platform::Uuid bootstrap_principal_uuid{};
  core::platform::Uuid service_principal_uuid{};
  core::platform::Uuid construction_transaction_uuid{};
  // (Q274, 2026-11-19: the receipt carries no service password; was a
  // 16-byte field here.)
  std::string diagnostic_code;
  std::string diagnostic_detail;
};

inline bool NativeFixtureReceiptUuid(const engine::internal_api::EngineApiResult& result,
                                     std::string_view name, core::platform::Uuid* out) {
  for (const auto& row : result.result_shape.rows)
    for (const auto& field : row.fields)
      if (field.first == name) {
        if (field.second.isSqlNull() || field.second.binary_value.size() != out->bytes.size()) return false;
        std::copy(field.second.binary_value.begin(), field.second.binary_value.end(), out->bytes.begin());
        return true;
      }
  return false;
}

// The fixture's default total_pages per page size (see CreateNativeFixtureDatabase): the pre-2026-12-15 default plus the measured
// resource content extent.
inline std::uint64_t NativeFixtureDefaultTotalPages(std::uint32_t page_size) {
  // the content extent: NativeResourceContentPages (native_resource_content_extent.hpp, the same measured figures)
  const std::uint64_t content = NativeResourceContentPages(page_size);
  switch (page_size) {
    case 4096: return 4096u + content;
    case 8192: return 2048u + content;
    // OLD (2026-12-15, reverted 2026-12-16): `case 16384: return 1024u + content;` -- 1024 free-room pages at 16384, because the growth
    // low-water mark min(0.5 x increment, 10% x total_pages) counted the pack extent (320 pages at 16384, above the ~200 free pages 512
    // leaves) and the served file grew 640 pages at first open (native_wire_exchange_16k). NEW (owner ruling C1, 2026-12-16;
    // SB_GROWTH_LOW_WATER_DATA_USABLE): the engine takes the 10% over the data-usable pages (total minus the static resource extent),
    // 51 pages at 16384 again, so 16384 is back on the default free room.
    default: return 512u + content;
  }
}

inline NativeFixtureCreateResult CreateNativeFixtureDatabase(const NativeFixtureCreateRequest& in) {
  namespace api = engine::internal_api;
  api::EngineCreateLifecycleRequest request;
  request.context.request_id = "native-create-test-fixture";
  request.context.database_path = in.path.string();
  request.context.security_context_present = true;
  request.context.server_policy_seed_pack_root = in.policy_seed_pack_root;
  request.context.server_resource_seed_pack_root = in.resource_seed_pack_root;  // SB_NATIVE_TEXT_DEFAULTS
  request.database_format = api::EngineDatabaseFormat::native;
  request.database_name = in.database_name;
  request.database_language = in.language;
  // NEW (collation in the database, owner 2026-12-15 Q1; sizing, not weakening): every native create now stores the whole initial resource
  // pack (RSAC content pages right after the control block), so the default grows by exactly that content extent as MEASURED by
  // proof_r0_capacity --measure (the minimum's rise): 4096 +20686, 8192 +8175, 16384 +3719, 32768 +1881, 65536 +961, 131072 +543 pages.
  // The free room a test had above the catalog is unchanged. OLD default: 8192 ? 2048u : 4096 ? 4096u : 512u (the line kept below).
  // OLD: const auto total_pages = in.total_pages != 0 ? in.total_pages : (in.page_size == 8192 ? 2048u : in.page_size == 4096 ? 4096u : 512u);
  const auto total_pages = in.total_pages != 0 ? in.total_pages : NativeFixtureDefaultTotalPages(in.page_size);  // NEW: 4096 -> 4096 pages (16 MiB, the 8K default's byte size): 512 pages of 4096 bytes is refused DATABASE.CREATE_TOTAL_PAGES_INSUFFICIENT (capacity_exceeded bound=total_pages), the catalog needs more small pages. OLD: 8192 ? 2048 : 512;
  request.option_envelopes.push_back("page_size:" + std::to_string(in.page_size));
  request.option_envelopes.push_back("total_pages:" + std::to_string(total_pages));
  request.option_envelopes.push_back("bootstrap_principal_name:" + in.bootstrap_principal_name);
  request.option_envelopes.push_back("bootstrap_credential_fingerprint:" + in.bootstrap_credential_fingerprint);
  request.option_envelopes.push_back("internal_service_principal_name:" + in.service_principal_name);
  NativeFixtureCreateResult out;
  out.api = api::EngineCreateLifecycle(request);
  if (!out.api.ok) {
    if (!out.api.diagnostics.empty()) {
      out.diagnostic_code = out.api.diagnostics.front().code;
      out.diagnostic_detail = out.api.diagnostics.front().detail;
    }
    return out;
  }
  out.ok = NativeFixtureReceiptUuid(out.api, "database_uuid", &out.database_uuid) &&
           NativeFixtureReceiptUuid(out.api, "filespace_uuid", &out.filespace_uuid) &&
           NativeFixtureReceiptUuid(out.api, "bootstrap_principal_uuid", &out.bootstrap_principal_uuid) &&
           NativeFixtureReceiptUuid(out.api, "service_principal_uuid", &out.service_principal_uuid) &&
           NativeFixtureReceiptUuid(out.api, "construction_transaction_uuid", &out.construction_transaction_uuid);
  if (!out.ok) out.diagnostic_code = "TEST.NATIVE_FIXTURE.RECEIPT_INCOMPLETE";
  return out;
}

}  // namespace scratchbird::tests
