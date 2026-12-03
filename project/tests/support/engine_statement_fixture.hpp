// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "durable_authorization_fixture.hpp"
#include "published_mga_table_fixture.hpp"
#include "server_engine_bridge/statement_context.hpp"
#include "transaction/transaction_api.hpp"
#include <algorithm>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
namespace scratchbird::tests {
namespace api = engine::internal_api;
class FixtureEngineSession {
 public:
  explicit FixtureEngineSession(const api::EngineRequestContext& context) {
    sb_engine_open_params_v1_t open{};
    open.struct_size = sizeof(open);
    open.abi_version = SB_ENGINE_ABI_VERSION_PACKED;
    open.database_path_utf8 = context.database_path.data();
    open.database_path_size = context.database_path.size();
    open.mode = SB_ENGINE_OPEN_VALIDATION_ONLY;
    // OLD: the open's result was not requested, so a refused open threw "engine fixture engine open failed" with no cause.  NEW: the result is
    // requested so Check prints the refusal's diagnostic codes (symbolic code, message key, detail) before it throws.
    sb_engine_result_t open_result = nullptr;
    const auto open_status = sb_engine_open(&open, &engine_, &open_result);
    Check(open_status, open_result, "engine open");
    sb_engine_session_params_v1_t begin{};
    begin.struct_size = sizeof(begin);
    begin.abi_version = SB_ENGINE_ABI_VERSION_PACKED;
    std::copy(context.principal_uuid.bytes.begin(), context.principal_uuid.bytes.end(),
              begin.effective_user_uuid.bytes);
    std::copy(context.session_uuid.bytes.begin(), context.session_uuid.bytes.end(),
              begin.session_uuid.bytes);
    begin.default_language_utf8 = "en";
    begin.default_language_size = 2;
    begin.trust_mode = SB_ENGINE_TRUST_SERVER_ISOLATED;
    try {
      Check(sb_engine_session_begin(engine_, &begin, &session_, nullptr), nullptr,
            "session begin");
    } catch (...) {
      // A failed constructor has no destructor to retain/retry raw handles.
      // Refuse further execution if its unwind cannot close them.
      try { Close(); }
      catch (const std::exception& error) {
        std::cerr << "engine fixture construction cleanup failed: " << error.what() << '\n';
        std::terminate();
      }
      throw;
    }
  }
  ~FixtureEngineSession() {
    try { Close(); }
    catch (const std::exception& error) {
      std::cerr << "engine fixture cleanup failed: " << error.what() << '\n';
      std::terminate();
    }
  }
  // A refused close retains the handle for retry. Call before removing files;
  // successful return, not owner destruction alone, is the cleanup evidence.
  void Close() {
    sb_engine_session_end_params_v1_t end{};
    end.struct_size = sizeof(end);
    end.abi_version = SB_ENGINE_ABI_VERSION_PACKED;
    end.rollback_active_transactions = 1;
    end.cancel_open_results = 1;
    if (session_) {
      sb_engine_result_t result = nullptr;
      const auto status = sb_engine_session_end(session_, &end, &result);
      if (status == SB_ENGINE_STATUS_OK) session_ = nullptr;
      Check(status, result, "session end");
    }
    if (engine_) {
      sb_engine_result_t result = nullptr;
      const auto status = sb_engine_close(engine_, &result);
      if (status == SB_ENGINE_STATUS_OK) engine_ = nullptr;
      Check(status, result, "engine close");
    }
  }
  FixtureEngineSession(const FixtureEngineSession&) = delete;
  FixtureEngineSession& operator=(const FixtureEngineSession&) = delete;
  sb_engine_session_t get() const { return session_; }
  static void Check(sb_engine_status_t status, sb_engine_result_t result,
                    const char* phase) {
    if (status != SB_ENGINE_STATUS_OK && result != nullptr) {
      sb_engine_diagnostic_set_view_t diagnostics{};
      if (sb_engine_result_diagnostics(result, &diagnostics) == SB_ENGINE_STATUS_OK) {
        for (std::size_t i = 0; i < diagnostics.diagnostic_count; ++i) {
          const auto& d = diagnostics.diagnostics[i];
          for (const auto text : {d.symbolic_code, d.message_key, d.safe_detail}) {
            if (text.data) std::cerr.write(text.data, text.size_bytes);
            std::cerr << ':';
          }
          std::cerr << '\n';
        }
      }
    }
    if (result && sb_engine_result_release(result) != SB_ENGINE_STATUS_OK) {
      std::cerr << "engine fixture diagnostic release failed during " << phase << '\n';
      std::terminate();
    }
    if (status != SB_ENGINE_STATUS_OK)
      throw std::runtime_error(std::string("engine fixture ") + phase + " failed");
  }
 private:
  sb_engine_handle_t engine_ = nullptr;
  sb_engine_session_t session_ = nullptr;
};

class FixtureEngineStatement {
 public:
  FixtureEngineStatement(const FixtureEngineSession& session, const api::EngineRequestContext& base) {
    namespace bridge = scratchbird::server_engine_bridge;
    bridge::StatementContextAcquireRequest request;
    request.engine_context = &base;
    request.exact_transaction_uuid = base.transaction_uuid;
    bridge::StatementContextReceiptView view;
    sb_engine_result_t result = nullptr;
    const auto status = bridge::AcquireStatementContextReceipt(
        session.get(), &request, &receipt_, &view, &result);
    FixtureEngineSession::Check(status, result, "statement acquisition");
    result = nullptr;
    const auto copied = bridge::CopyStatementContextEngineContextV1(
        receipt_, &context, &result);
    try {
      FixtureEngineSession::Check(copied, result, "statement context copy");
    } catch (...) {
      try { Release(); }
      catch (const std::exception& error) {
        std::cerr << "statement fixture construction cleanup failed: " << error.what() << '\n';
        std::terminate();
      }
      throw;
    }
  }
  ~FixtureEngineStatement() {
    try { Release(); }
    catch (const std::exception& error) {
      std::cerr << "statement fixture cleanup failed: " << error.what() << '\n';
      std::terminate();
    }
  }
  void Release() {
    if (!receipt_) return;
    const auto status = scratchbird::server_engine_bridge::ReleaseStatementContextReceipt(receipt_);
    // Session shutdown may already have completed this exact receipt's
    // retirement. The owning engine confirms that terminal state; a fixture
    // which outlives its session must not turn successful cleanup into abort.
    // All other errors retain the handle and remain failures for retry.
    if (status == SB_ENGINE_STATUS_OK || status == SB_ENGINE_STATUS_ALREADY_RELEASED) {
      receipt_ = {};
      return;
    }
    FixtureEngineSession::Check(status, nullptr, "statement release");
  }
  FixtureEngineStatement(const FixtureEngineStatement&) = delete;
  FixtureEngineStatement& operator=(const FixtureEngineStatement&) = delete;
  scratchbird::server_engine_bridge::StatementContextReceiptHandle receipt() const noexcept { return receipt_; }
  api::EngineRequestContext context;
 private:
  scratchbird::server_engine_bridge::StatementContextReceiptHandle receipt_;
};


// Returned test requests keep the engine-issued statement receipt alive through
// the API call; copying a request shares that receipt without minting authority.
template<class Request>
struct FixtureEngineRequest : Request {
  FixtureEngineRequest(const FixtureEngineSession& session,
                       const api::EngineRequestContext& context)
      : statement(std::make_shared<FixtureEngineStatement>(session, context)) {
    this->context = statement->context;
  }
  scratchbird::server_engine_bridge::StatementContextReceiptHandle statement_receipt() const noexcept {
    return statement->receipt();
  }
 private:
  std::shared_ptr<FixtureEngineStatement> statement;
};

inline void ConfigureCredentialedFixtureBootstrap(storage::database::DatabaseCreateConfig& create) {
  create.require_resource_seed_pack = true;
  create.allow_minimal_resource_bootstrap = false;
  create.resource_seed_pack_root =
      (std::filesystem::path(__FILE__).lexically_normal().parent_path().parent_path().parent_path() /
       "resources/seed-packs/initial-resource-pack").string();
  // The installed metric policy files, as production create passes them
  // (METRIC-BOOTSTRAP-CONFIG-DEFAULTS-001): every family a default agent needs.
  {
    const auto templates =
        std::filesystem::path(__FILE__).lexically_normal().parent_path().parent_path().parent_path() /
        "config/templates";
    create.metric_policy_defaults_path = (templates / "metric-policy-defaults.conf").string();
    create.metric_policy_families_path = (templates / "metric-policy-families.conf").string();
  }
  create.bootstrap_principal_name = "fixture_owner";
  create.require_bootstrap_principal = true;
  create.allow_uncredentialed_bootstrap = false;
  create.bootstrap_credential_fingerprint =
      "local-password-pbkdf2-sha256:v1:iterations=600000:"
      "salt=0123456789abcdef0123456789abcdef:"
      "verifier=58a793aad0bd6840ad8d92f6627a23f6142c4ce58210c5f135ea3e2134d43142";
}
inline api::EngineRequestContext BootstrapFixtureOwnerContext(
    const storage::database::DatabaseCreateConfig& create) {
  api::EngineRequestContext context;
  context.database_path = create.path;
  context.database_uuid = create.database_uuid.value;
  context.default_root_uuid = create.filespace_uuid.value;
  context.session_uuid = api::GenerateCrudEngineUuid("object");
  context.trust_mode = api::EngineTrustMode::server_isolated;
  context.security_context_present = true;
  // Fresh bootstrap session epochs, matching engine session admission. Object
  // descriptor generations are obtained separately from catalog publication.
  context.catalog_generation_id = 1;
  context.security_epoch = 1;
  context.resource_epoch = 1;
  context.name_resolution_epoch = 1;
  context.datatype_catalog_snapshot_uuid = api::kBootstrapDatatypeCatalogUuid;
  context.datatype_catalog_generation = api::kBootstrapDatatypeCatalogGeneration;
  context.datatype_registry_generation = api::kBootstrapDatatypeRegistryGeneration;
  const auto bootstrap = storage::database::ReadDatabaseBootstrapSecurityCatalog(create.path);
  if (!bootstrap.ok() || !bootstrap.state.present || !bootstrap.state.committed_by_inventory)
    throw std::runtime_error("fixture durable bootstrap owner is missing");
  context.principal_uuid = bootstrap.state.principal_uuid.value;
  MaterializeBootstrapFixtureAuthorization(context);
  return context;
}

// The bootstrap owner's materialized context with a transaction the engine
// began itself. Fixtures that wrote a transaction straight into the inventory
// and invented a principal were refused at every catalog write
// (SECURITY.AUTHORIZATION.CONTEXT_REQUIRED). Needs a credentialed create
// (ConfigureCredentialedFixtureBootstrap).
inline api::EngineRequestContext BeginFixtureOwnerTransaction(
    const storage::database::DatabaseCreateConfig& create, std::string request_id) {
  api::EngineBeginTransactionRequest begin;
  begin.context = BootstrapFixtureOwnerContext(create);
  begin.context.request_id = std::move(request_id);
  begin.isolation_level = "read_committed";
  begin.transaction_policy_profile.encoded_profiles.push_back("fail_closed:true");
  begin.transaction_policy_profile.encoded_profiles.push_back("transaction_read_only:false");
  begin.transaction_policy_profile.encoded_profiles.push_back("transaction_read_mode:read_write");
  const auto begun = api::EngineBeginTransaction(begin);
  if (!begun.ok || begun.local_transaction_id == 0) {
    std::string detail;
    for (const auto& d : begun.diagnostics) detail += d.code + ":" + d.detail + ";";
    throw std::runtime_error("fixture owner transaction begin failed: " + detail);
  }
  auto context = begin.context;
  context.transaction_uuid = begun.transaction_uuid;
  context.local_transaction_id = begun.local_transaction_id;
  context.snapshot_visible_through_local_transaction_id =
      begun.snapshot_visible_through_local_transaction_id;
  context.transaction_isolation_level = "read_committed";
  return context;
}
} // namespace scratchbird::tests
