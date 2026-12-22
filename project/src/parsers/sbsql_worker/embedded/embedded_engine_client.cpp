#include "wire/public_result_packet.hpp"
// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SBSQL_EMBEDDED_ENGINE_CLIENT

#include "embedded/embedded_engine_client.hpp"
#include "core/uuid/uuid.hpp"
#include "name_resolution/name_resolution.hpp"
#include "core/catalog/catalog_language.hpp"
#include "engine/internal_api/catalog/name_list_api.hpp"
#include "wire/parser_server_ipc/binary_identity_io.hpp"
#include "wire/parser_server_ipc/disconnect_result_validation.hpp"
#include "wire/parser_server_ipc/sbps_statement_management_bind_codec.hpp"
#include "engine/sblr/sblr_stmt_prepare_runtime.hpp"
#include "engine/sblr/sblr_stmt_execute_direct_runtime.hpp"
#include "engine/sblr/sblr_stmt_execute_runtime.hpp"
#include "engine/sblr/sblr_stmt_free_runtime.hpp"
#include "engine/sblr/sblr_stmt_cancel_runtime.hpp"
#include "engine/sblr/sblr_parameter_bind_runtime.hpp"
#include "engine/sblr/sblr_result_page_runtime.hpp"
#include "engine/sblr/sblr_query_explain_runtime.hpp"
#include "engine/sblr/sblr_name_resolve_runtime.hpp"
#include "engine/sblr/sblr_catalog_introspect_runtime.hpp"
#include "engine/sblr/sblr_ddl_create_schema_runtime.hpp"
#include "engine/sblr/sblr_sec_alter_policy_runtime.hpp"
#include "engine/sblr/sblr_ddl_create_procedure_runtime.hpp"
#include "engine/sblr/sblr_procedure_invoke_runtime.hpp"
#include "engine/sblr/sblr_ddl_create_trigger_runtime.hpp"
#include "engine/sblr/sblr_ddl_alter_trigger_runtime.hpp"
#include "engine/sblr/sblr_ddl_drop_trigger_runtime.hpp"
#include "engine/sblr/sblr_parse_text_runtime.hpp"
#include "engine/sblr/sblr_catalog_epoch_check_runtime.hpp"
#include "engine/sblr/sblr_database_attach_runtime.hpp"
#include "engine/sblr/sblr_source_artifact_runtime.hpp"
#include "engine/sblr/sblr_optimizer_stats_read_runtime.hpp"
#include "engine/sblr/sblr_optimizer_stats_drop_runtime.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
#include "engine_host.hpp"
#include "ipc_server.hpp"
#include "sbps.hpp"
#include "sblr_dispatch_server.hpp"
#include "session_registry.hpp"
#include "server_agent_runtime.hpp"
#include "startup.hpp"
#if !defined(_WIN32)
#include "process_crypto_owner.hpp"
#include "embedded_process_host.hpp"  // SB_EMBEDDED_PROCESS_HOST
#endif
#endif

namespace scratchbird::parser::sbsql {
namespace {

void AddDiagnostic(MessageVectorSet* messages,
                   std::string code,
                   std::string message,
                   std::string detail = {}) {
  if (messages == nullptr) return;
  std::vector<Field> fields;
  if (!detail.empty()) fields.push_back({"detail", std::move(detail)});
  messages->diagnostics.push_back(MakeDiagnostic(std::move(code),
                                                 "ERROR",
                                                 std::move(message),
                                                 "sbp_sbsql.embedded",
                                                 std::move(fields)));
}

std::string StripDevBootstrapPrefix(std::string value) {
  constexpr std::string_view kPrefix = "dev_bootstrap_path:";
  if (value.rfind(kPrefix, 0) == 0) value.erase(0, kPrefix.size());
  return value;
}

std::string NormalizeLanguageTag(std::string_view value) {
  return value.empty() ? "en" : std::string(value);
}

std::string LanguageProfileForTag(std::string_view value) {
  const std::string tag = NormalizeLanguageTag(value);
  if (tag == "en") return "sbsql.builtin.recovery.en";
  return "sbsql.language-profile." + tag;
}

std::string InputFallbackTagForTag(std::string_view value) {
  const std::string tag = NormalizeLanguageTag(value);
  return tag == "en" ? std::string{} : "en";
}

void ApplyEmbeddedLanguageContext(SessionContext* session,
                                  std::string_view requested_language_tag,
                                  std::uint64_t language_resource_epoch,
                                  std::uint64_t localized_name_epoch) {
  if (session == nullptr) return;
  session->default_language = "en";
  session->language_tag = NormalizeLanguageTag(requested_language_tag);
  session->language_profile = LanguageProfileForTag(session->language_tag);
  session->input_syntax_profile = "sbsql.syntax.standard";
  session->input_language_fallback_tag =
      InputFallbackTagForTag(session->language_tag);
  session->common_resource_hash = "builtin.common.sbsql.v1";
  session->resource_compatibility_identity = "sbsql.resource.compat.v1";
  session->resource_version_identity = "sbsql.resource-pack.v1";
  session->language_resource_epoch = language_resource_epoch;
  session->localized_name_epoch = localized_name_epoch;
  if (session->message_resource_epoch == 0) session->message_resource_epoch = 1;
}

std::uint16_t GetU16(const std::vector<std::uint8_t>& data, std::size_t offset) {
  return static_cast<std::uint16_t>(data[offset]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[offset + 1]) << 8u);
}

std::uint64_t GetU64(const std::vector<std::uint8_t>& data, std::size_t offset) {
  std::uint64_t out = 0;
  for (int shift = 0; shift < 64; shift += 8) {
    out |= static_cast<std::uint64_t>(data[offset + static_cast<std::size_t>(shift / 8)]) << shift;
  }
  return out;
}

void PutU8(std::vector<std::uint8_t>* out, std::uint8_t value) {
  out->push_back(value);
}

void PutU16(std::vector<std::uint8_t>* out, std::uint16_t value) {
  out->push_back(static_cast<std::uint8_t>(value & 0xffu));
  out->push_back(static_cast<std::uint8_t>((value >> 8u) & 0xffu));
}

void PutU32(std::vector<std::uint8_t>* out, std::uint32_t value) {
  for (std::size_t i = 0; i < sizeof(value); ++i) {
    out->push_back(static_cast<std::uint8_t>((value >> (i * 8U)) & 0xffU));
  }
}

void PutU64(std::vector<std::uint8_t>* out, std::uint64_t value) {
  for (int shift = 0; shift < 64; shift += 8) {
    out->push_back(static_cast<std::uint8_t>((value >> shift) & 0xffu));
  }
}

void PutUuid(std::vector<std::uint8_t>* out, const std::array<std::uint8_t, 16>& uuid) {
  out->insert(out->end(), uuid.begin(), uuid.end());
}

void PutString(std::vector<std::uint8_t>* out, std::string_view value) {
  PutU16(out, static_cast<std::uint16_t>(value.size()));
  out->insert(out->end(), value.begin(), value.end());
}

bool ReadString(const std::vector<std::uint8_t>& data, std::size_t* offset, std::string* out) {
  if (offset == nullptr || out == nullptr || *offset + 2 > data.size()) return false;
  const auto length = GetU16(data, *offset);
  *offset += 2;
  if (*offset + length > data.size()) return false;
  out->assign(reinterpret_cast<const char*>(data.data() + *offset), length);
  *offset += length;
  return true;
}

std::array<std::uint8_t, 16> GetUuid(const std::vector<std::uint8_t>& data,
                                     std::size_t offset) {
  std::array<std::uint8_t, 16> uuid{};
  if (offset + uuid.size() <= data.size()) {
    std::memcpy(uuid.data(), data.data() + offset, uuid.size());
  }
  return uuid;
}

bool PopulateTransactionStateFromPayload(std::string_view payload,
                                         ServerExecutionResult* result) {
  if (result == nullptr) return false;
  if (payload.empty()) return true;
  auto line_value = [&](std::string_view key) -> std::optional<std::string> {
    if (payload.starts_with(scratchbird::wire::public_result::kMagic))
      return scratchbird::wire::public_result::Value(payload, key);
    std::size_t pos = 0;
    while (pos < payload.size()) {
      const auto end = payload.find('\n', pos);
      const auto line = payload.substr(pos, end == std::string_view::npos
                                                ? std::string_view::npos
                                                : end - pos);
      if (line.rfind(key, 0) == 0 && line.size() > key.size() && line[key.size()] == '=') {
        return std::string(line.substr(key.size() + 1));
      }
      if (end == std::string_view::npos) break;
      pos = end + 1;
    }
    return std::nullopt;
  };
  auto parse_u64 = [](const std::string& value) -> std::uint64_t {
    try {
      return static_cast<std::uint64_t>(std::stoull(value));
    } catch (...) {
      return 0;
    }
  };
  const auto affected_rows = line_value("server_affected_rows");
  if (affected_rows) {
    result->affected_rows = parse_u64(*affected_rows);
    result->affected_rows_present = true;
  }
  const auto replacement_id = line_value("replacement_local_transaction_id");
  const auto active_id = line_value("local_transaction_id");
  if (replacement_id || active_id) {
    const auto local_id = parse_u64(replacement_id.value_or(active_id.value_or("0")));
    const auto identity_field = scratchbird::wire::public_result::Find(
        payload, replacement_id ? "replacement_transaction_uuid" : "transaction_uuid");
    scratchbird::core::platform::Uuid identity;
    if (identity_field) {
      if (identity_field->kind != scratchbird::wire::public_result::Kind::uuid ||
          identity_field->value.size() != identity.bytes.size()) return false;
      std::memcpy(identity.bytes.data(), identity_field->value.data(), identity.bytes.size());
      if (local_id != 0 && !scratchbird::core::uuid::IsEngineIdentityUuid(identity)) return false;
      if (local_id == 0 && !identity.is_nil()) return false;
    } else if (local_id != 0) {
      return false;
    }
    result->transaction_state_present = true;
    result->local_transaction_id = local_id;
    result->snapshot_visible_through_local_transaction_id =
        parse_u64(line_value(replacement_id ? "replacement_snapshot_visible_through_local_transaction_id"
                                            : "snapshot_visible_through_local_transaction_id")
                      .value_or("0"));
    result->transaction_uuid = identity;
    result->transaction_timestamp =
        line_value(replacement_id ? "replacement_transaction_timestamp" : "transaction_timestamp")
            .value_or("");
  }
  return true;
}

#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)

constexpr std::uint32_t kSchemaAuthHandoffV1 = 3001;
constexpr std::uint32_t kSchemaAttachRequestV1 = 3003;

void AddServerDiagnostics(const std::vector<scratchbird::server::ServerDiagnostic>& diagnostics,
                          MessageVectorSet* messages) {
  if (messages == nullptr) return;
  for (const auto& diagnostic : diagnostics) {
    std::vector<Field> fields;
    for (const auto& field : diagnostic.fields) {
      fields.push_back({field.key, field.value});
    }
    messages->diagnostics.push_back(MakeDiagnostic(
        diagnostic.code.empty() ? "PARSER_SERVER_IPC.EMBEDDED_REJECTED" : diagnostic.code,
        diagnostic.severity == scratchbird::server::ServerDiagnosticSeverity::kInfo
            ? "INFO"
            : (diagnostic.severity == scratchbird::server::ServerDiagnosticSeverity::kWarning
                   ? "WARNING" : "ERROR"),
        diagnostic.safe_message.empty() ? diagnostic.message_key : diagnostic.safe_message,
        "sbp_sbsql.embedded",
        std::move(fields)));
  }
}

scratchbird::server::sbps::Frame BaseConnectionFrame(
    scratchbird::server::sbps::MessageType message_type,
    std::uint32_t schema_id,
    const std::array<std::uint8_t, 16>& connection_uuid,
    const std::array<std::uint8_t, 16>& session_uuid = {}) {
  scratchbird::server::sbps::Frame frame;
  frame.header.message_type = static_cast<std::uint16_t>(message_type);
  frame.header.payload_schema_id = schema_id;
  frame.header.request_uuid = scratchbird::server::sbps::MakeUuidV7Bytes();
  frame.header.sequence_number = 1;
  frame.header.connection_uuid = connection_uuid;
  frame.header.session_uuid = session_uuid;
  return frame;
}

scratchbird::server::sbps::Frame BaseFrame(std::uint16_t message_type,
                                           const SessionContext& session) {
  scratchbird::server::sbps::Frame frame;
  frame.header.message_type = message_type;
  frame.header.request_uuid = scratchbird::server::sbps::MakeUuidV7Bytes();
  frame.header.sequence_number = 1;
  frame.header.session_uuid = session.session_uuid.bytes;
  frame.header.connection_uuid = session.connection_uuid.bytes;
  return frame;
}

constexpr std::uint32_t kExecuteSblrV1PayloadSchema = 4003;

std::vector<std::uint8_t> EncodeAuthPayload(
    const AuthCredentialEnvelope& credentials,
    const std::array<std::uint8_t, 16>& connection_uuid) {
  std::vector<std::uint8_t> out;
  PutUuid(&out, connection_uuid);
  PutU8(&out, credentials.credential_evidence_present ? 1 : 0);
  PutU8(&out, credentials.credential_invalid ? 1 : 0);
  PutU8(&out, credentials.mfa_required ? 1 : 0);
  PutU8(&out, credentials.mfa_evidence_present ? 1 : 0);
  PutString(&out, credentials.provider_family.empty() ? "local_password" : credentials.provider_family);
  PutString(&out, credentials.principal);
  PutString(&out, credentials.requested_database.empty() ? "default" : credentials.requested_database);
  PutString(&out, credentials.requested_language.empty() ? "en" : credentials.requested_language);
  PutString(&out, credentials.credential_evidence);
  PutString(&out, credentials.application_name);
  return out;
}

std::vector<std::uint8_t> EncodeAttachPayload(
    const std::array<std::uint8_t, 16>& connection_uuid,
    const std::array<std::uint8_t, 16>& auth_context_uuid,
    std::string_view requested_database) {
  std::vector<std::uint8_t> out;
  PutUuid(&out, connection_uuid);
  PutUuid(&out, auth_context_uuid);
  PutString(&out, requested_database.empty() ? "default" : requested_database);
  PutString(&out, "read_write");
  return out;
}

std::vector<std::uint8_t> EncodeResolveNamePayload(const SessionContext& session,
                                                   std::string_view presented_name,
                                                   bool quoted,
                                                   std::string_view object_class,
                                                   const ParserConfig& config) {
  std::vector<std::uint8_t> out;
  PutString(&out, presented_name);
  PutU8(&out, quoted ? 1 : 0);
  // This legacy field is an identifier-profile name, not a UUID slot.
  const std::string identifier_profile = "sbsql_v3";
  PutString(&out, identifier_profile);
  PutString(&out, session.default_language.empty() ? "en" : session.default_language);
  std::string search_path;
  for (const auto& item : session.search_path) {
    if (!search_path.empty()) search_path.push_back(',');
    search_path += item;
  }
  PutString(&out, search_path);
  PutString(&out, object_class);
  (void)config;
  return out;
}

std::vector<std::uint8_t> EncodeRenderUuidPayload(const scratchbird::core::platform::Uuid& object_uuid) {
  std::vector<std::uint8_t> out;
  PutUuid(&out, object_uuid.bytes);
  return out;
}

PublicNameResolutionResult DecodePublicNamePayload(const std::vector<std::uint8_t>& payload,
                                                   std::string_view success_outcome) {
  PublicNameResolutionResult result;
  std::size_t offset = 0;
  std::string outcome;
  if (!ReadString(payload, &offset, &outcome) || offset + 16 > payload.size()) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.NAME_RESULT_INVALID",
        "ERROR",
        "The embedded public name response payload is malformed.",
        "sbp_sbsql.embedded"));
    return result;
  }
  const auto object_uuid = GetUuid(payload, offset);
  offset += 16;
  std::string canonical_name;
  std::string object_class;
  if (!ReadString(payload, &offset, &canonical_name) ||
      !ReadString(payload, &offset, &object_class) ||
      offset + 16 > payload.size()) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.NAME_RESULT_INVALID",
        "ERROR",
        "The embedded public name response payload is malformed.",
        "sbp_sbsql.embedded"));
    return result;
  }
  result.catalog_epoch = GetU64(payload, offset);
  offset += 8;
  result.security_epoch = GetU64(payload, offset);
  offset += 8;
  if (outcome != success_outcome) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "SBSQL.NAME_RESOLUTION.NOT_FOUND_OR_NOT_VISIBLE",
        "ERROR",
        "object name could not be resolved or is not visible",
        "sbp_sbsql.embedded"));
    return result;
  }
  result.resolved = true;
  result.object_uuid = scratchbird::core::platform::Uuid{object_uuid};
  result.canonical_name = canonical_name;
  result.object_class = object_class;
  return result;
}

ServerExecutionResult DecodeExecutePayload(
    const scratchbird::server::SessionOperationResult& operation) {
  ServerExecutionResult result;
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  std::size_t offset = 0;
  std::string outcome;
  if (!ReadString(operation.payload, &offset, &outcome) || outcome != "accepted" ||
      offset + 16 + 16 + 8 > operation.payload.size()) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.EXECUTE_RESULT_INVALID",
        "ERROR",
        "The embedded execute result payload is malformed.",
        "sbp_sbsql.embedded"));
    return result;
  }
  offset += 16;
  result.cursor_uuid = scratchbird::core::platform::Uuid{GetUuid(operation.payload, offset)};
  offset += 16;
  result.row_count = GetU64(operation.payload, offset);
  offset += 8;
  if (!ReadString(operation.payload, &offset, &result.operation_id) ||
      !ReadString(operation.payload, &offset, &result.row_packet)) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.EXECUTE_RESULT_INVALID",
        "ERROR",
        "The embedded execute result payload is malformed.",
        "sbp_sbsql.embedded"));
    return result;
  }
  std::string detail;
  if (!ReadString(operation.payload, &offset, &detail) ||
      offset >= operation.payload.size()) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.EXECUTE_RESULT_INVALID", "ERROR",
        "The embedded execute cursor descriptor trailer is absent.",
        "sbp_sbsql.embedded"));
    return result;
  }
  const bool cursor_present =
      !result.cursor_uuid.is_nil();
  const std::uint8_t descriptor_present = operation.payload[offset++];
  if (descriptor_present != (cursor_present ? 1 : 0)) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "SERVER.STREAM.DESCRIPTOR_INVALID", "ERROR",
        "The embedded cursor result descriptor presence is inconsistent.",
        "sbp_sbsql.embedded"));
    return result;
  }
  if (descriptor_present != 0) {
    if (offset + 16 + 2 + 8 + 16 * 5 + 8 + 8 != operation.payload.size()) {
      result.messages.diagnostics.push_back(MakeDiagnostic(
          "SERVER.STREAM.DESCRIPTOR_INVALID", "ERROR",
          "The embedded cursor stream descriptor is malformed.",
          "sbp_sbsql.embedded"));
      return result;
    }
    auto& descriptor = result.cursor_stream_descriptor;
    descriptor.present = true;
    descriptor.stream_descriptor_uuid =
        scratchbird::core::platform::Uuid{GetUuid(operation.payload, offset)};
    offset += 16;
    descriptor.descriptor_version = GetU16(operation.payload, offset);
    offset += 2;
    descriptor.descriptor_generation = GetU64(operation.payload, offset);
    offset += 8;
    descriptor.cursor_uuid =
        scratchbird::core::platform::Uuid{GetUuid(operation.payload, offset)};
    offset += 16;
    descriptor.execution_uuid =
        scratchbird::core::platform::Uuid{GetUuid(operation.payload, offset)};
    offset += 16;
    descriptor.result_set_uuid =
        scratchbird::core::platform::Uuid{GetUuid(operation.payload, offset)};
    offset += 16;
    descriptor.row_descriptor_uuid =
        scratchbird::core::platform::Uuid{GetUuid(operation.payload, offset)};
    offset += 16;
    descriptor.snapshot_uuid =
        scratchbird::core::platform::Uuid{GetUuid(operation.payload, offset)};
    offset += 16;
    descriptor.max_chunk_rows = GetU64(operation.payload, offset);
    offset += 8;
    descriptor.max_chunk_bytes = GetU64(operation.payload, offset);
    offset += 8;
    if (!descriptor.complete() || descriptor.cursor_uuid != result.cursor_uuid) {
      result.messages.diagnostics.push_back(MakeDiagnostic(
          "SERVER.STREAM.DESCRIPTOR_INVALID", "ERROR",
          "The embedded cursor stream descriptor does not bind the cursor.",
          "sbp_sbsql.embedded"));
      return result;
    }
  }
  if (offset != operation.payload.size()) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.EXECUTE_RESULT_INVALID", "ERROR",
        "The embedded execute result contains trailing bytes.",
        "sbp_sbsql.embedded"));
    return result;
  }
  if (!PopulateTransactionStateFromPayload(result.row_packet, &result)) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.EXECUTE_RESULT_INVALID", "ERROR",
        "The embedded transaction result contains an invalid transaction UUID.",
        "sbp_sbsql.embedded"));
    return result;
  }
  result.accepted = true;
  return result;
}

#endif

}  // namespace

struct EmbeddedEngineClient::Impl {
  explicit Impl(ParserConfig cfg) : config(std::move(cfg)) {}

  ParserConfig config;

#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  // SEARCH_KEY: SB_EMBEDDED_RUNS_SERVER_STARTUP (owner 2026-12-14: "embedded sbsql should run the same startup steps as the server's open process").
  // Declaration order is the close order, reversed: the registry (sessions) goes first, then the agent runtime (L5 and its children stopped
  // cooperatively, every thread joined), then the engine state (the database loop closes and clears the crypto delegate), then the emergency
  // reserve, and the process crypto owner LAST, as SBsrv's main keeps its owner alive until every hosted owner is gone.
  // The crypto owner is constructed on the thread that runs EnsureStarted (it is thread-affine, like SBsrv's) and this client must be destroyed
  // on that thread. It is ONE per process: its bootstrap identities are claimed once per process and its close runs OPENSSL_cleanup, exactly
  // as at SBsrv's exit, so a second native embedded open in the same process is refused.
  // NEW (SB_EMBEDDED_PROCESS_HOST, owner 2026-12-21): the reserve and the crypto owner are no longer this client's; they are the
  // process host's, kept for the life of the process, so a create and several opens share them (see ProcessHostHold below). The
  // client must still be destroyed on the thread that opened it (the host's owner thread).
  // OLD (2026-12-14): this client owned the process crypto owner and the emergency reserve itself (members process_crypto and
  // process_emergency_reserve), so one native embedded open per process.
  // NEW (SB_EMBEDDED_PROCESS_HOST, owner 2026-12-21: create then open in the same process; several embedded databases open at
  // once): the process steps belong to the process host (server/embedded_process_host.hpp), which every embedded engine user of
  // the process shares. This member is this client's hold on it; it is declared FIRST so it is released LAST, after the agents and
  // the engine state are gone (the order SBsrv's main keeps for its own owner).
  struct ProcessHostHold {
    bool held = false;
    std::thread::id acquirer{};
    ~ProcessHostHold() {
      if (held) scratchbird::server::ReleaseEmbeddedProcessHost(acquirer);
    }
  } process_host;
  scratchbird::server::ServerProcessCryptoOwner* process_crypto = nullptr;
  // SB_EMBEDDED_PROCESS_HOST: this client's hold on the process steps, taken once (EnsureStarted, a standalone create, or the
  // parser before it derives a create's verifier: the process crypto owner must be the process's first OpenSSL user).
  bool AcquireProcessHost(MessageVectorSet* messages) {
    if (process_host.held) return true;
    scratchbird::server::ServerBootstrapConfig process_config;  // the embedded defaults (EnsureStarted's config differs only in database fields)
    auto acquired = scratchbird::server::AcquireEmbeddedProcessHost(process_config);
    if (!acquired.ok) {
      AddServerDiagnostics(acquired.diagnostics, messages);
      if (messages != nullptr && messages->diagnostics.empty()) {
        AddDiagnostic(messages, "SBSQL.EMBEDDED.ENGINE_OPEN_FAILED", "embedded engine could not run the process startup steps");
      }
      return false;
    }
    process_host.held = true;
    process_host.acquirer = std::this_thread::get_id();
    process_crypto = acquired.crypto;
    return true;
  }
  scratchbird::server::HostedEngineState engine_state;
  scratchbird::server::ServerAgentRuntime agents;
  scratchbird::server::ServerSessionRegistry registry;
  bool started = false;
#if defined(SB_EMBEDDED_CLIENT_EXTERNAL_ENGINE_TEST_SEAM)
  // TEST ONLY (see embedded_engine_client.hpp): an engine state and a registry owned by the test; null in every production build (the macro is
  // never defined there, so this block, BindExternalEngineForTest and LastExecuteRowPacketForTest are not compiled).
  scratchbird::server::HostedEngineState* external_engine_state = nullptr;
  scratchbird::server::ServerSessionRegistry* external_registry = nullptr;
  std::string last_execute_row_packet;
  std::string last_execute_server_diagnostics;
  std::vector<std::string> literal_binding_requests;  // SBLN / SBLF requests sent since the last ResetLastExecuteForTest
#endif
  // Every handler call goes through these two: the client's own state and registry (always, in production), or the test's (only when the test seam
  // bound them).
  scratchbird::server::HostedEngineState& State() {
#if defined(SB_EMBEDDED_CLIENT_EXTERNAL_ENGINE_TEST_SEAM)
    if (external_engine_state != nullptr) return *external_engine_state;
#endif
    return engine_state;
  }
  scratchbird::server::ServerSessionRegistry& Registry() {
#if defined(SB_EMBEDDED_CLIENT_EXTERNAL_ENGINE_TEST_SEAM)
    if (external_registry != nullptr) return *external_registry;
#endif
    return registry;
  }
  std::array<std::uint8_t, 16> parser_package_uuid{};
  std::array<std::uint8_t, 16> dialect_profile_uuid{};

  void EnsureEmbeddedParserIdentity() {
    if (parser_package_uuid == std::array<std::uint8_t, 16>{}) {
      parser_package_uuid = scratchbird::server::sbps::MakeUuidV7Bytes();
    }
    if (dialect_profile_uuid == std::array<std::uint8_t, 16>{}) {
      dialect_profile_uuid = scratchbird::server::sbps::MakeUuidV7Bytes();
    }
  }

  void AdmitEmbeddedParserIdentity(
      const std::array<std::uint8_t, 16>& connection_uuid) {
    EnsureEmbeddedParserIdentity();
    scratchbird::server::ServerAdmittedParserChannelIdentity identity;
    identity.parser_package_uuid = parser_package_uuid;
    identity.dialect_profile_uuid = dialect_profile_uuid;
    identity.parser_package_version_major =
        config.parser_api_major == 0 ? kSbsqlWorkerParserApiCurrentMajor
                                     : config.parser_api_major;
    identity.parser_package_version_minor = 0;
    identity.parser_package_version_patch = 0;
    Registry().admitted_parser_identity_by_connection_uuid.insert_or_assign(
        scratchbird::core::platform::Uuid{connection_uuid}, identity);
  }

  bool PublishCanonicalNativeSessionIdentity(SessionContext* session) {
    if (session == nullptr || session->session_uuid.is_nil()) return false;
    const auto found = Registry().sessions_by_uuid.find(session->session_uuid);
    if (found == Registry().sessions_by_uuid.end()) return false;
    EnsureEmbeddedParserIdentity();
    if (found->second.admitted_parser_package_uuid ==
        std::array<std::uint8_t, 16>{}) {
      found->second.admitted_parser_package_uuid = parser_package_uuid;
      found->second.admitted_dialect_profile_uuid = dialect_profile_uuid;
      found->second.admitted_parser_package_version_major =
          config.parser_api_major == 0 ? kSbsqlWorkerParserApiCurrentMajor
                                       : config.parser_api_major;
      found->second.admitted_parser_package_version_minor = 0;
      found->second.admitted_parser_package_version_patch = 0;
    }
    // Embedded direct execution does not negotiate a physical SBPS socket,
    // but it invokes the same authenticated handlers and exact schemas.  Mark
    // only the capabilities actually provided by this in-process route.
    found->second.transaction_routing_v2_negotiated = true;
    found->second.relation_descriptor_projection_v3_negotiated = true;
    session->admitted_parser_package_uuid = scratchbird::core::platform::Uuid{
        found->second.admitted_parser_package_uuid};
    session->admitted_dialect_profile_uuid = scratchbird::core::platform::Uuid{
        found->second.admitted_dialect_profile_uuid};
    // The fixture attach path can issue its parser identity only here. Publish
    // the actual admitted dialect after issuance, never the earlier nil value.
    session->dialect_profile_uuid = session->admitted_dialect_profile_uuid;
    session->admitted_parser_package_version_major =
        found->second.admitted_parser_package_version_major;
    session->admitted_parser_package_version_minor =
        found->second.admitted_parser_package_version_minor;
    session->admitted_parser_package_version_patch =
        found->second.admitted_parser_package_version_patch;
    session->transaction_routing_v2_negotiated = true;
    session->relation_descriptor_projection_v3_negotiated = true;
    return true;
  }

  // SEARCH_KEY: SB_PARSER_NAME_LIST (Part B step S4). List-and-compare resolution on a NATIVE served database: the
  // parser asks the engine for the names of a scope in a language (ListNames, in-process: no frame, no wire schema),
  // caches the pages per (scope, language), compares them with the SBsql rules of parsers/shared/name_resolution, and
  // then sends the engine the matched entry's STORED spelling. Fresh on every call: a one-entry probe of the database
  // root returns the names digest, and a changed digest drops the cached pages and the resolved search path.
  // A session of a database that is not native served, a refused list (any code), a miss, an ambiguity, or a name the
  // stored spelling cannot carry in dotted text: nullopt, and the caller sends the typed name exactly as before.
  struct NameListState {
    explicit NameListState(scratchbird::parsers::name_resolution::PageFetcher fetch)
        : source(std::move(fetch),
                 [](std::string_view tag) -> std::optional<scratchbird::parsers::name_resolution::Uuid16> {
                   const auto language = scratchbird::core::catalog::CatalogLanguageForTag(tag);
                   if (!language) return std::nullopt;
                   scratchbird::parsers::name_resolution::Uuid16 out{};
                   std::copy(language->bytes.begin(), language->bytes.end(), out.begin());
                   return out;
                 },
                 [](std::uint16_t kind) { return scratchbird::engine::internal_api::NameRegistryObjectClassText(kind); }),
          cache(source) {}
    scratchbird::parsers::name_resolution::ListedNameSource source;
    scratchbird::parsers::name_resolution::NameListCache cache;
    std::optional<std::uint64_t> digest;
    std::optional<std::vector<scratchbird::parsers::name_resolution::Uuid16>> search_path;
  };
  std::map<scratchbird::core::platform::Uuid, std::unique_ptr<NameListState>> name_list_state;

  std::optional<std::string> ResolveByList(const SessionContext& session, std::string_view presented_name, bool quoted,
                                           std::string_view object_class) {
    namespace nr = scratchbird::parsers::name_resolution;
    if (session.session_uuid.is_nil() || session.database_uuid.is_nil()) return std::nullopt;
    const auto components = nr::SplitPresentedName(presented_name, quoted);
    if (!components) return std::nullopt;
    auto found = name_list_state.find(session.session_uuid);
    if (found == name_list_state.end()) {
      const auto session_uuid = session.session_uuid;
      nr::PageFetcher fetch = [this, session_uuid](const nr::Uuid16& scope, const nr::Uuid16& language,
                                                   const std::string& continuation, std::uint32_t max_entries) {
        nr::ListedPage page;
        scratchbird::core::platform::Uuid scope_uuid, language_uuid;
        std::copy(scope.begin(), scope.end(), scope_uuid.bytes.begin());
        std::copy(language.begin(), language.end(), language_uuid.bytes.begin());
        const auto listed = scratchbird::server::ListNamesForEmbedded(&Registry(), session_uuid, scope_uuid, language_uuid,
                                                                       continuation, max_entries);
        page.ok = listed.ok;
        page.refusal_code = listed.diagnostic.code;
        page.more = listed.more;
        page.next_continuation = listed.next_continuation;
        page.names_digest = listed.names_digest;
        for (const auto& e : listed.entries) {
          nr::ListedName name;
          std::copy(e.name_entry_uuid.bytes.begin(), e.name_entry_uuid.bytes.end(), name.entry.begin());
          std::copy(e.object_uuid.bytes.begin(), e.object_uuid.bytes.end(), name.object.begin());
          std::copy(e.language_uuid.bytes.begin(), e.language_uuid.bytes.end(), name.language.begin());
          name.name = e.name;
          name.object_kind = e.object_kind;
          name.name_class = e.name_class;
          name.default_for_language = e.default_for_language;
          name.default_for_object = e.default_for_object;
          name.is_fallback = e.is_fallback;
          name.was_quoted = e.was_quoted;
          page.entries.push_back(std::move(name));
        }
        return page;
      };
      found = name_list_state.emplace(session.session_uuid, std::make_unique<NameListState>(std::move(fetch))).first;
    }
    auto& state = *found->second;
    nr::Uuid16 root{};
    std::copy(session.database_uuid.bytes.begin(), session.database_uuid.bytes.end(), root.begin());
    nr::ResolutionContext context;
    context.default_root = root;
    context.session_language = session.language_tag.empty() ? std::string("en") : session.language_tag;
    context.default_language = session.default_language.empty() ? std::string("en") : session.default_language;
    std::uint64_t digest = 0;
    if (!state.source.Probe(root, context.session_language, &digest)) return std::nullopt;
    if (state.digest && *state.digest != digest) {
      state.cache.OnTransactionEnd();
      state.search_path.reset();
    }
    state.digest = digest;
    state.source.ResetFailure();
    const auto& rule = nr::SbsqlNameFoldRule();
    if (!state.search_path) {
      // The session's search path is held as schema UUIDs, resolved once per snapshot (owner 2026-11-24).
      std::vector<nr::Uuid16> resolved;
      for (const auto& item : session.search_path) {
        nr::ResolveRequest schema;
        schema.path = {{item, false}};
        schema.accepts_class = [](const std::string& c) { return c == "schema"; };
        const auto outcome = nr::Resolve(rule, state.cache, context, schema);
        if (outcome.status == nr::ResolveStatus::found) resolved.push_back(outcome.entry.object);
      }
      state.search_path = std::move(resolved);
    }
    if (state.source.failed()) return std::nullopt;
    context.search_path = *state.search_path;
    nr::ResolveRequest request;
    request.path = *components;
    const std::string wanted(object_class);
    if (!wanted.empty() && wanted != "relation") request.accepts_class = [wanted](const std::string& c) { return c == wanted; };
    const auto outcome = nr::Resolve(rule, state.cache, context, request);
    if (state.source.failed()) return std::nullopt;
    return nr::StoredPresentedName(outcome);
  }

  bool EnsureStarted(std::string requested_database, MessageVectorSet* messages) {
    if (started) return true;
    std::string database_path = StripDevBootstrapPrefix(config.embedded_database_path);
    if (database_path.empty()) database_path = StripDevBootstrapPrefix(config.database_token);
    if ((database_path.empty() || database_path == "default") &&
        !requested_database.empty() && requested_database != "default") {
      database_path = StripDevBootstrapPrefix(std::move(requested_database));
    }
    if (database_path.empty() || database_path == "default") {
      AddDiagnostic(messages,
                    "SBSQL.EMBEDDED.DATABASE_PATH_REQUIRED",
                    "embedded SBsql requires a database path");
      return false;
    }

    scratchbird::server::ServerBootstrapConfig server_config;
    server_config.database_default_path = database_path;
    // Database creation is exclusively owned by the approved embedded first-
    // principal bootstrap path shared by SBsql and SBsec. An embedded client
    // may open an existing database, but it must never turn a connection
    // attempt into create-time publication.
    server_config.database_auto_create = false;
    server_config.allow_uncredentialed_fixture_database =
        config.allow_uncredentialed_fixture_database;
    server_config.database_ownership_prelocked = config.embedded_database_ownership_prelocked;
    server_config.database_ownership_owner_kind = "embedded";
    server_config.embedded_direct_mode = true;
    server_config.database_open_mode = "normal";
    server_config.sbps_enabled = false;
    // SB_CREATE_DETACHED_FILE_NOT_OPENED_BY_CREATOR (owner 2026-12-19): the embedding program's server pack roots.
    if (!config.embedded_policy_seed_pack_root.empty())
      server_config.database_policy_seed_pack_root = config.embedded_policy_seed_pack_root;
    if (!config.embedded_resource_seed_pack_root.empty())
      server_config.database_resource_seed_pack_root = config.embedded_resource_seed_pack_root;
    // SEARCH_KEY: SB_EMBEDDED_L5_NOT_AUTOSTARTED (owner direction 2026-10-30).
    // OLD: "Embedded opening never starts L5 or any agent. The program embedding
    // the engine may start the agent runtime itself if it wants agents to do
    // the work; otherwise it performs those tasks itself."
    // NEW (owner direction 2026-12-14: "embedded sbsql should run the same
    // startup steps as the server's open process"; SB_EMBEDDED_RUNS_SERVER_STARTUP):
    // the 2026-10-30 rule still holds for the ENGINE: opening it
    // (StartHostedEngine with no crypto owner) starts no agent. SBsql is the
    // program embedding the engine, and it now CHOOSES to start the agent
    // runtime itself, through the server's own code, in the server's order:
    //   1. the process steps (memory policy and manager, the process crypto
    //      owner, the host probe, the emergency reserve): BootstrapServerProcess,
    //      the function SBsrv's startup runs;
    //   2. the read-only open with FCMA/PAMA's adopt checks: StartHostedEngine
    //      with that crypto owner, as SBsrv's main calls it;
    //   3. L5, PAMA's first reconciliation, the write gate during the startup
    //      pass only, then the seal (or, with no L5 on a restricted/failed
    //      database, the seal alone): ServerAgentRuntime::StartCoordinator, the
    //      call SBsrv's IPC endpoint makes before it binds.
    // What SBsrv does after step 3 (the SBPS endpoint, listeners) is not done
    // here. Close stops the agents cooperatively before the database closes
    // (member order above), as SBsrv's drain does.
    // A prelocked ownership handoff (the C++ driver's legacy route) cannot open
    // a native file at all (ARCH.DATABASE_OWNERSHIP_LEGACY_REFUSED), so it takes
    // no process crypto owner and stays exactly as before.
    scratchbird::server::ServerProcessCryptoOwner* crypto = nullptr;
#if !defined(_WIN32)
    if (!server_config.database_ownership_prelocked) {
      // OLD (2026-12-14): a client that had already run the process steps refused a second open (SBSQL.EMBEDDED.PROCESS_STEPS_ALREADY_RUN,
      // "open a new process"), and this client constructed the crypto owner and ran BootstrapServerProcess itself.
      // NEW (SB_EMBEDDED_PROCESS_HOST, owner 2026-12-21): the process host runs them once for the whole process (the same
      // BootstrapServerProcess, same order, same diagnostics) and every later open or create of the process shares them.
      if (!AcquireProcessHost(messages)) return false;
      crypto = process_crypto;
    }
#endif
    auto hosted = scratchbird::server::StartHostedEngine(server_config, nullptr, crypto);
    if (!hosted.ok()) {
      AddServerDiagnostics(hosted.diagnostics, messages);
      if (messages != nullptr && messages->diagnostics.empty()) {
        AddDiagnostic(messages,
                      "SBSQL.EMBEDDED.ENGINE_OPEN_FAILED",
                      "embedded engine could not open the database");
      }
      return false;
    }
    engine_state = std::move(hosted.state);
    std::vector<scratchbird::server::ServerDiagnostic> agent_diagnostics;
    if (!agents.StartCoordinator(server_config, engine_state, &agent_diagnostics, nullptr)) {
      // As SBsrv: a coordinator refusal (e.g. SB_DIAG_AGENT_COORDINATOR_REQUIRED on a serving database) is fatal to the open. Stop what
      // started, then close the database.
      (void)agents.Stop();
      { scratchbird::server::HostedEngineState closing = std::move(engine_state); }  // destroyed in its own member order (runtimes before locks)
      engine_state = {};
      AddServerDiagnostics(agent_diagnostics, messages);
      if (messages != nullptr && messages->diagnostics.empty()) {
        AddDiagnostic(messages, "SBSQL.EMBEDDED.ENGINE_OPEN_FAILED", "embedded engine could not start its agent runtime");
      }
      return false;
    }
    started = true;
    return true;
  }
#endif
};

EmbeddedEngineClient::EmbeddedEngineClient(ParserConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

EmbeddedEngineClient::~EmbeddedEngineClient() = default;

#if defined(SB_EMBEDDED_CLIENT_EXTERNAL_ENGINE_TEST_SEAM) && defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
// SEARCH_KEY: SB_EMBEDDED_CLIENT_EXTERNAL_ENGINE_TEST_SEAM. TEST ONLY; not compiled into any production library.
void EmbeddedEngineClient::BindExternalEngineForTest(scratchbird::server::HostedEngineState* engine_state,
                                                     scratchbird::server::ServerSessionRegistry* registry) {
  impl_->external_engine_state = engine_state;
  impl_->external_registry = registry;
  // the engine is already open (the test's served database): EnsureStarted must not try to open a path
  impl_->started = engine_state != nullptr && registry != nullptr;
}

const std::string& EmbeddedEngineClient::LastExecuteRowPacketForTest() const { return impl_->last_execute_row_packet; }
const std::string& EmbeddedEngineClient::LastExecuteServerDiagnosticsForTest() const { return impl_->last_execute_server_diagnostics; }
const std::vector<std::string>& EmbeddedEngineClient::LiteralBindingRequestsForTest() const { return impl_->literal_binding_requests; }
const scratchbird::server::HostedEngineState* EmbeddedEngineClient::OwnEngineStateForTest() const {
  return impl_->started && impl_->external_engine_state == nullptr ? &impl_->engine_state : nullptr;
}
const scratchbird::server::ServerSessionRegistry* EmbeddedEngineClient::OwnRegistryForTest() const {
  return impl_->started && impl_->external_registry == nullptr ? &impl_->registry : nullptr;
}
void EmbeddedEngineClient::ResetLastExecuteForTest() {
  impl_->literal_binding_requests.clear();
  impl_->last_execute_row_packet.clear();
  impl_->last_execute_server_diagnostics.clear();
}
#endif

// SEARCH_KEY: SB_CREATE_DETACHED_FILE_NOT_OPENED_BY_CREATOR (owner 2026-12-19, A = 1, B = 1; C = 1 planned names in production).
// See the header. The parser's check runs BEFORE the create is sent (SB_PARSER_PLANNED_CREATE_NAMES): the engine is
// byte-exact, so a caller name that is another planned name under the SBsql rule (a case variant, root / Root against the
// reserved ROOT) is refused here with its SBSQL.CREATE.* code and no create reaches the server. Diagnostics carry codes and
// class tokens only, never a name or a path.
DetachedCreateDatabaseOutcome EmbeddedEngineClient::CreateDatabaseDetached(const SessionContext& session,
                                                                           const DetachedCreateDatabaseSpec& spec) {
  DetachedCreateDatabaseOutcome out;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  // OLD (2026-12-19): the plan, the SBsql rule and the create were written out here. NEW (2026-12-20, SB_CREATE_TWO_PATHS): the
  // same three steps are RunPlannedCreate (lifecycle/create_database_route.cpp), shared with the SBPS route (P2) and the
  // standalone create (P1), so "nothing is sent on a conflict" is one piece of code. The transports below are the server's
  // in-process functions for this client's own host; the create also passes the host state so the engine refuses a target the
  // host's catalog declares as a filespace member (SB_CREATE_TARGET_HOST_DECLARED_MEMBER).
  const auto refuse = [&](std::string code, std::string detail) {
    out.code = code;
    AddDiagnostic(&out.messages, std::move(code), "detached database create refused", std::move(detail));
    return out;
  };
  if (!session.authenticated || session.session_uuid.is_nil()) return refuse("SBSQL.AUTH.REQUIRED", "create_detached_requires_a_session");
  const auto to_server = [](const DetachedCreateDatabaseSpec& in) {
    scratchbird::server::DetachedCreateDatabaseRequest request;
    request.target_path = in.target_path;
    request.database_name = in.database_name;
    std::copy(in.database_language.begin(), in.database_language.end(), request.database_language.bytes.begin());
    request.page_size_bytes = in.page_size_bytes;
    request.total_pages = in.total_pages;
    request.bootstrap_principal_name = in.bootstrap_principal_name;
    request.bootstrap_credential_fingerprint = in.bootstrap_credential_fingerprint;
    request.internal_service_principal_name = in.internal_service_principal_name;
    return request;
  };
  const auto plan = [&](const DetachedCreateDatabaseSpec& in) {
    CreatePlanStep step;
    auto request = to_server(in);
    const auto planned = scratchbird::server::PlanCreateNamesForEmbedded(&impl_->Registry(), session.session_uuid, request);
    std::fill(request.bootstrap_credential_fingerprint.begin(), request.bootstrap_credential_fingerprint.end(), '\0');
    if (!planned.ok) {
      const auto& d = planned.diagnostics.empty() ? scratchbird::engine::internal_api::EngineApiDiagnostic{} : planned.diagnostics.front();
      step.code = d.code;
      AddDiagnostic(&step.messages, d.code, "detached database create refused by the engine's plan", d.detail);
      return step;
    }
    for (const auto& e : planned.names) {
      ipc::create_detached::PlannedName n;
      n.object = e.object_uuid.bytes;
      n.scope = e.scope_uuid.bytes;
      n.language = e.language_uuid.bytes;
      n.object_kind = e.object_kind;
      n.name = e.name;
      n.was_quoted = e.was_quoted;
      n.quote_style = e.quote_style;
      n.name_class = e.name_class;
      n.origin = static_cast<std::uint8_t>(e.origin);
      step.names.push_back(std::move(n));
    }
    step.ok = true;
    return step;
  };
  const auto create = [&](const DetachedCreateDatabaseSpec& in) {
    CreateWriteStep step;
    auto request = to_server(in);
    const auto made = scratchbird::server::CreateDatabaseDetachedForEmbedded(&impl_->Registry(), session.session_uuid, request, &impl_->State());
    std::fill(request.bootstrap_credential_fingerprint.begin(), request.bootstrap_credential_fingerprint.end(), '\0');
    if (!made.engine.ok) {
      const auto& d = made.engine.diagnostics.empty() ? scratchbird::engine::internal_api::EngineApiDiagnostic{}
                                                      : made.engine.diagnostics.front();
      step.code = d.code;
      AddDiagnostic(&step.messages, d.code, "detached database create refused by the server", d.detail);
      return step;
    }
    step.ok = true;
    step.database_uuid = made.database_uuid;
    step.path = made.path;
    return step;
  };
  out = RunPlannedCreate(spec, plan, create);
#else
  (void)session;
  (void)spec;
  out.code = "SBSQL.EMBEDDED.DIRECT_DISABLED";
  AddDiagnostic(&out.messages, out.code, "embedded engine direct mode is not compiled in");
#endif
  return out;
}

bool EmbeddedEngineClient::DatabaseOpen() const {
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  return impl_->started;
#else
  return false;
#endif
}

// SEARCH_KEY: SB_EMBEDDED_PROCESS_HOST (owner 2026-12-21). See the header.
bool EmbeddedEngineClient::EnsureProcessSteps(MessageVectorSet* messages) {
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT) && !defined(_WIN32)
#if defined(SB_EMBEDDED_CLIENT_EXTERNAL_ENGINE_TEST_SEAM)
  if (impl_->external_engine_state != nullptr) return true;  // the test's own engine and crypto owner
#endif
  if (impl_->config.embedded_database_ownership_prelocked) return true;  // the legacy prelocked route takes no process steps
  return impl_->AcquireProcessHost(messages);
#else
  (void)messages;
  return true;
#endif
}

// SEARCH_KEY: SB_CREATE_TWO_PATHS (owner 2026-12-20, path 1). See the header. Nothing here touches impl_'s engine state,
// registry, agents or crypto owner: the create is the engine's, through the server library's standalone functions, and the
// engine closes the file before they return.
DetachedCreateDatabaseOutcome EmbeddedEngineClient::CreateDatabaseStandalone(const DetachedCreateDatabaseSpec& spec) {
  DetachedCreateDatabaseOutcome out;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (impl_->started) {
    out.code = "SBSQL.CREATE_DATABASE.EMBEDDED_DATABASE_OPEN";
    AddDiagnostic(&out.messages, out.code, "a standalone create needs a client with no database open", "embedded_client_has_a_database_open");
    return out;
  }
  // OLD: "The engine's create allocates through the process memory manager; a client that has opened nothing has not configured it
  // (the SBsql bootstrap configures the same default policy before its create)" -- it configured the local engine policy here when
  // nothing had, so a later embedded open in this process met MEMORY.DEFAULT_MANAGER_ALREADY_INITIALIZED (and, the create having used
  // OpenSSL first, CRYPTO.PROFILE.UNAVAILABLE).
  // NEW (SB_EMBEDDED_PROCESS_HOST, owner 2026-12-21): the create runs under the process host's steps, the same ones every embedded
  // open of this process shares, so the file can be opened afterwards in the same process. The hold is released after the create.
#if !defined(_WIN32)
  // The client's hold (taken here if the parser has not taken it already) lasts as long as the client.
  if (!impl_->AcquireProcessHost(&out.messages)) {
    out.code = "SBSQL.CREATE_DATABASE.MEMORY_UNAVAILABLE";
    AddDiagnostic(&out.messages, out.code, "the process's engine steps could not be run", "embedded_process_host_refused");
    return out;
  }
#else
  if (!scratchbird::core::memory::DefaultMemoryManagerState().initialized) {
    const auto configured = scratchbird::core::memory::ConfigureDefaultMemoryManager(
        scratchbird::core::memory::DefaultLocalEngineMemoryPolicy(), "sbsql.embedded.create_standalone");
    if (!configured.ok()) {
      out.code = "SBSQL.CREATE_DATABASE.MEMORY_UNAVAILABLE";
      AddDiagnostic(&out.messages, out.code, "the process memory manager could not be configured", "default_memory_manager_not_configured");
      return out;
    }
  }
#endif
  scratchbird::server::StandaloneCreateRoots roots;
  roots.policy_seed_pack_root = impl_->config.embedded_policy_seed_pack_root;
  roots.resource_seed_pack_root = impl_->config.embedded_resource_seed_pack_root;
  const auto to_server = [](const DetachedCreateDatabaseSpec& in) {
    scratchbird::server::DetachedCreateDatabaseRequest request;
    request.target_path = in.target_path;
    request.database_name = in.database_name;
    std::copy(in.database_language.begin(), in.database_language.end(), request.database_language.bytes.begin());
    request.page_size_bytes = in.page_size_bytes;
    request.total_pages = in.total_pages;
    request.bootstrap_principal_name = in.bootstrap_principal_name;
    request.bootstrap_credential_fingerprint = in.bootstrap_credential_fingerprint;
    request.internal_service_principal_name = in.internal_service_principal_name;
    return request;
  };
  const auto plan = [&](const DetachedCreateDatabaseSpec& in) {
    CreatePlanStep step;
    auto request = to_server(in);
    const auto planned = scratchbird::server::PlanCreateNamesStandalone(request, roots);
    std::fill(request.bootstrap_credential_fingerprint.begin(), request.bootstrap_credential_fingerprint.end(), '\0');
    if (!planned.ok) {
      const auto& d = planned.diagnostics.empty() ? scratchbird::engine::internal_api::EngineApiDiagnostic{} : planned.diagnostics.front();
      step.code = d.code;
      AddDiagnostic(&step.messages, d.code, "database create refused by the engine's plan", d.detail);
      return step;
    }
    for (const auto& e : planned.names) {
      ipc::create_detached::PlannedName n;
      n.object = e.object_uuid.bytes;
      n.scope = e.scope_uuid.bytes;
      n.language = e.language_uuid.bytes;
      n.object_kind = e.object_kind;
      n.name = e.name;
      n.was_quoted = e.was_quoted;
      n.quote_style = e.quote_style;
      n.name_class = e.name_class;
      n.origin = static_cast<std::uint8_t>(e.origin);
      step.names.push_back(std::move(n));
    }
    step.ok = true;
    return step;
  };
  const auto create = [&](const DetachedCreateDatabaseSpec& in) {
    CreateWriteStep step;
    auto request = to_server(in);
    const auto made = scratchbird::server::CreateDatabaseStandalone(request, roots);
    std::fill(request.bootstrap_credential_fingerprint.begin(), request.bootstrap_credential_fingerprint.end(), '\0');
    if (!made.engine.ok) {
      const auto& d = made.engine.diagnostics.empty() ? scratchbird::engine::internal_api::EngineApiDiagnostic{}
                                                      : made.engine.diagnostics.front();
      step.code = d.code;
      AddDiagnostic(&step.messages, d.code, "database create refused by the engine", d.detail);
      return step;
    }
    step.ok = true;
    step.database_uuid = made.database_uuid;
    step.path = made.path;
    return step;
  };
  out = RunPlannedCreate(spec, plan, create);
#else
  (void)spec;
  out.code = "SBSQL.EMBEDDED.DIRECT_DISABLED";
  AddDiagnostic(&out.messages, out.code, "embedded engine direct mode is not compiled in");
#endif
  return out;
}

bool EmbeddedEngineClient::AuthenticateAndAttach(
    const AuthCredentialEnvelope& credentials,
    SessionContext* session,
    MessageVectorSet* messages) {
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (session == nullptr) {
    AddDiagnostic(messages, "PARSER_SERVER_IPC.SESSION_CONTEXT_MISSING",
                  "The parser session context is unavailable.");
    return false;
  }
  if (!impl_->EnsureStarted(credentials.requested_database, messages)) return false;

  const auto connection_uuid = scratchbird::server::sbps::MakeUuidV7Bytes();
  impl_->AdmitEmbeddedParserIdentity(connection_uuid);
  auto auth_frame = BaseConnectionFrame(
      scratchbird::server::sbps::MessageType::kAuthHandoff,
      kSchemaAuthHandoffV1,
      connection_uuid);
  auth_frame.payload = EncodeAuthPayload(credentials, connection_uuid);
  const auto auth_response = scratchbird::server::HandleAuthHandoff(
      &impl_->Registry(),
      impl_->State(),
      auth_frame);
  if (!auth_response.accepted) {
    AddServerDiagnostics(auth_response.diagnostics, messages);
    if (messages != nullptr && messages->diagnostics.empty()) {
      AddDiagnostic(messages,
                    "SECURITY.AUTHENTICATION.FAILED",
                    "embedded direct authentication was rejected by the engine");
    }
    return false;
  }

  std::size_t offset = 0;
  std::string auth_outcome;
  if (!ReadString(auth_response.payload, &offset, &auth_outcome) ||
      auth_outcome != "accepted" ||
      offset + 16 * 4 + 8 > auth_response.payload.size()) {
    AddDiagnostic(messages,
                  "PARSER_SERVER_IPC.AUTH_RESULT_INVALID",
                  "The embedded authentication result payload is malformed.");
    return false;
  }
  const auto auth_context_uuid = GetUuid(auth_response.payload, offset);
  offset += 16;
  offset += 16;  // auth session UUID
  offset += 16;  // principal UUID
  offset += 16;  // effective user UUID
  offset += 8;   // security epoch

  auto attach_frame = BaseConnectionFrame(
      scratchbird::server::sbps::MessageType::kAttachDatabase,
      kSchemaAttachRequestV1,
      connection_uuid);
  attach_frame.payload =
      EncodeAttachPayload(connection_uuid, auth_context_uuid, credentials.requested_database);
  const auto attached = scratchbird::server::HandleAttachDatabase(
      &impl_->Registry(),
      impl_->State(),
      attach_frame);
  if (!attached.accepted) {
    AddServerDiagnostics(attached.diagnostics, messages);
    if (messages != nullptr && messages->diagnostics.empty()) {
      AddDiagnostic(messages,
                    "PARSER_SERVER_IPC.ATTACH_DATABASE_FAILED",
                    "embedded direct database attach was rejected by the engine");
    }
    return false;
  }

  offset = 0;
  std::string attach_outcome;
  if (!ReadString(attached.payload, &offset, &attach_outcome) ||
      attach_outcome != "accepted" ||
      offset + 32 > attached.payload.size()) {
    AddDiagnostic(messages,
                  "PARSER_SERVER_IPC.ATTACH_RESULT_INVALID",
                  "The embedded attach result payload is malformed.");
    return false;
  }
  const auto session_uuid = GetUuid(attached.payload, offset);
  offset += 16;
  const auto user_uuid = GetUuid(attached.payload, offset);
  offset += 16;
  std::string database_path;
  scratchbird::core::platform::Uuid database_uuid;
  std::string attach_mode;
  if (!ReadString(attached.payload, &offset, &database_path) ||
      !scratchbird::wire::parser_server_ipc::ReadEngineIdentityUuid(attached.payload, &offset, &database_uuid) ||
      !ReadString(attached.payload, &offset, &attach_mode) ||
      offset + 8 * 5 > attached.payload.size()) {
    AddDiagnostic(messages,
                  "PARSER_SERVER_IPC.ATTACH_RESULT_INVALID",
                  "The embedded attach result payload is malformed.");
    return false;
  }
  const auto catalog_generation = GetU64(attached.payload, offset);
  offset += 8;
  const auto attach_security_epoch = GetU64(attached.payload, offset);
  offset += 8;
  const auto policy_generation = GetU64(attached.payload, offset);
  offset += 8;
  const auto name_resolution_epoch = GetU64(attached.payload, offset);
  offset += 8;
  const auto descriptor_epoch = GetU64(attached.payload, offset);
  offset += 8;
  std::string attach_detail;
  std::string engine_health;
  if (!ReadString(attached.payload, &offset, &attach_detail) ||
      !ReadString(attached.payload, &offset, &engine_health) ||
      offset + 16 > attached.payload.size()) {
    AddDiagnostic(messages,
                  "PARSER_SERVER_IPC.ATTACH_RESULT_INVALID",
                  "The embedded attach result payload is malformed.");
    return false;
  }
  const auto local_transaction_id = GetU64(attached.payload, offset);
  offset += 8;
  const auto snapshot_visible_through_local_transaction_id = GetU64(attached.payload, offset);
  offset += 8;
  scratchbird::core::platform::Uuid transaction_uuid;
  std::string transaction_timestamp;
  if (!scratchbird::wire::parser_server_ipc::ReadEngineIdentityUuid(attached.payload, &offset, &transaction_uuid) ||
      !ReadString(attached.payload, &offset, &transaction_timestamp)) {
    AddDiagnostic(messages,
                  "PARSER_SERVER_IPC.ATTACH_RESULT_INVALID",
                  "The embedded attach result payload is malformed.");
    return false;
  }
  if (local_transaction_id == 0) {
    AddDiagnostic(messages,
                  "PARSER_SERVER_IPC.ATTACH_TRANSACTION_REQUIRED",
                  "Accepted embedded attach did not publish the required active transaction.");
    return false;
  }


  session->authenticated = true;
  session->session_uuid = scratchbird::core::platform::Uuid{session_uuid};
  session->connection_uuid = scratchbird::core::platform::Uuid{connection_uuid};
  session->database_uuid = database_uuid;
  session->authenticated_user_uuid = scratchbird::core::platform::Uuid{user_uuid};
  session->principal_claim = credentials.principal;
  session->auth_provider_family =
      credentials.provider_family.empty() ? "local_password" : credentials.provider_family;
  ApplyEmbeddedLanguageContext(session,
                               credentials.requested_language,
                               descriptor_epoch == 0 ? name_resolution_epoch
                                                     : descriptor_epoch,
                               name_resolution_epoch);
  session->search_path = {"sys", "public"};
  session->transaction_context = "always_active";
  session->local_transaction_id = local_transaction_id;
  session->snapshot_visible_through_local_transaction_id =
      snapshot_visible_through_local_transaction_id;
  session->transaction_uuid = transaction_uuid;
  session->transaction_timestamp = transaction_timestamp;
  session->catalog_epoch = catalog_generation;
  session->security_policy_epoch = attach_security_epoch == 0 ? policy_generation : attach_security_epoch;
  session->descriptor_epoch = descriptor_epoch == 0 ? name_resolution_epoch : descriptor_epoch;
  if (!impl_->PublishCanonicalNativeSessionIdentity(session)) {
    AddDiagnostic(messages,
                  "PARSER_SERVER_IPC.HELLO_IDENTITY_INVALID",
                  "embedded native parser admission identity was not bound to the authenticated session");
    session->authenticated = false;
    return false;
  }
  return true;
#else
  (void)credentials;
  (void)session;
  AddDiagnostic(messages,
                "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
  return false;
#endif
}

bool EmbeddedEngineClient::AuthenticateAndAttachSysarch(
    const AuthCredentialEnvelope& credentials,
    SessionContext* session,
    MessageVectorSet* messages) {
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (session == nullptr) {
    AddDiagnostic(messages, "PARSER_SERVER_IPC.SESSION_CONTEXT_MISSING",
                  "The parser session context is unavailable.");
    return false;
  }
  if (!impl_->EnsureStarted(credentials.requested_database, messages)) return false;
  auto attached = scratchbird::server::HandleEmbeddedSysarchAttach(
      &impl_->Registry(),
      impl_->State(),
      credentials.requested_database,
      credentials.application_name.empty() ? "sb_isql" : credentials.application_name);
  if (!attached.accepted) {
    AddServerDiagnostics(attached.diagnostics, messages);
    return false;
  }

  std::size_t offset = 0;
  std::string outcome;
  if (!ReadString(attached.payload, &offset, &outcome) || outcome != "accepted" ||
      offset + 32 > attached.payload.size()) {
    AddDiagnostic(messages,
                  "PARSER_SERVER_IPC.ATTACH_RESULT_INVALID",
                  "The embedded attach result payload is malformed.");
    return false;
  }
  const auto session_uuid = GetUuid(attached.payload, offset);
  offset += 16;
  const auto user_uuid = GetUuid(attached.payload, offset);
  offset += 16;
  std::string database_path;
  scratchbird::core::platform::Uuid database_uuid;
  std::string attach_mode;
  if (!ReadString(attached.payload, &offset, &database_path) ||
      !scratchbird::wire::parser_server_ipc::ReadEngineIdentityUuid(attached.payload, &offset, &database_uuid) ||
      !ReadString(attached.payload, &offset, &attach_mode) ||
      offset + 8 * 5 > attached.payload.size()) {
    AddDiagnostic(messages,
                  "PARSER_SERVER_IPC.ATTACH_RESULT_INVALID",
                  "The embedded attach result payload is malformed.");
    return false;
  }
  const auto catalog_generation = GetU64(attached.payload, offset);
  offset += 8;
  const auto attach_security_epoch = GetU64(attached.payload, offset);
  offset += 8;
  const auto policy_generation = GetU64(attached.payload, offset);
  offset += 8;
  const auto name_resolution_epoch = GetU64(attached.payload, offset);
  offset += 8;
  const auto descriptor_epoch = GetU64(attached.payload, offset);
  offset += 8;
  std::string attach_detail;
  std::string engine_health;
  if (!ReadString(attached.payload, &offset, &attach_detail) ||
      !ReadString(attached.payload, &offset, &engine_health) ||
      offset + 16 > attached.payload.size()) {
    AddDiagnostic(messages,
                  "PARSER_SERVER_IPC.ATTACH_RESULT_INVALID",
                  "The embedded attach result payload is malformed.");
    return false;
  }
  const auto local_transaction_id = GetU64(attached.payload, offset);
  offset += 8;
  const auto snapshot_visible_through_local_transaction_id = GetU64(attached.payload, offset);
  offset += 8;
  scratchbird::core::platform::Uuid transaction_uuid;
  std::string transaction_timestamp;
  if (!scratchbird::wire::parser_server_ipc::ReadEngineIdentityUuid(attached.payload, &offset, &transaction_uuid) ||
      !ReadString(attached.payload, &offset, &transaction_timestamp)) {
    AddDiagnostic(messages,
                  "PARSER_SERVER_IPC.ATTACH_RESULT_INVALID",
                  "The embedded attach result payload is malformed.");
    return false;
  }
  if (local_transaction_id == 0) {
    AddDiagnostic(messages,
                  "PARSER_SERVER_IPC.ATTACH_TRANSACTION_REQUIRED",
                  "Accepted embedded attach did not publish the required active transaction.");
    return false;
  }

  const auto found = impl_->Registry().sessions_by_uuid.find(
      scratchbird::core::platform::Uuid{session_uuid});

  session->authenticated = true;
  session->session_uuid = scratchbird::core::platform::Uuid{session_uuid};
  session->connection_uuid = found == impl_->Registry().sessions_by_uuid.end()
                                 ? session->session_uuid
                                 : scratchbird::core::platform::Uuid{found->second.connection_uuid};
  session->database_uuid = database_uuid;
  session->authenticated_user_uuid = scratchbird::core::platform::Uuid{user_uuid};
  session->principal_claim = "sysarch";
  session->auth_provider_family = "embedded_sysarch";
  ApplyEmbeddedLanguageContext(session,
                               credentials.requested_language,
                               descriptor_epoch == 0 ? name_resolution_epoch
                                                     : descriptor_epoch,
                               name_resolution_epoch);
  session->search_path = {"sys", "public"};
  session->transaction_context = "always_active";
  session->local_transaction_id = local_transaction_id;
  session->snapshot_visible_through_local_transaction_id =
      snapshot_visible_through_local_transaction_id;
  session->transaction_uuid = transaction_uuid;
  session->transaction_timestamp = transaction_timestamp;
  session->catalog_epoch = catalog_generation;
  session->security_policy_epoch = attach_security_epoch == 0 ? policy_generation : attach_security_epoch;
  session->descriptor_epoch = descriptor_epoch == 0 ? name_resolution_epoch : descriptor_epoch;
  if (!impl_->PublishCanonicalNativeSessionIdentity(session)) {
    AddDiagnostic(messages,
                  "PARSER_SERVER_IPC.HELLO_IDENTITY_INVALID",
                  "embedded native parser admission identity was not bound to the authenticated session");
    session->authenticated = false;
    return false;
  }
  return true;
#else
  (void)credentials;
  (void)session;
  AddDiagnostic(messages,
                "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
  return false;
#endif
}

PublicNameResolutionResult EmbeddedEngineClient::ResolveNamePublic(
    const SessionContext& session,
    std::string_view presented_name,
    bool quoted,
    std::string_view object_class,
    const ParserConfig& config) {
  PublicNameResolutionResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (!session.authenticated) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "SBSQL.AUTH.REQUIRED",
        "ERROR",
        "public name resolution requires an embedded session",
        "sbp_sbsql.embedded"));
    return result;
  }
  const bool require_relation_descriptor =
      object_class == "relation" || object_class == "table";
  ipc::ParserTransactionSelector transaction;
  transaction.local_transaction_id = session.local_transaction_id;
  transaction.transaction_uuid = session.transaction_uuid;
  if (require_relation_descriptor &&
      (!session.transaction_routing_v2_negotiated ||
       !session.relation_descriptor_projection_v3_negotiated ||
       !transaction.present())) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_V3_NOT_NEGOTIATED",
        "ERROR",
        "Embedded relation resolution requires the negotiated transaction-bound V3 projection route.",
        "sbp_sbsql.embedded"));
    return result;
  }
  // SB_PARSER_NAME_RESOLUTION (Part B step S1): the typed name, keyed by the SBsql rule (unquoted -> upper ASCII, quoted
  // exact). SB_ENGINE_NAME_BYTES_EXACT (2026-12-17): the engine no longer folds, so on a native database only the stored
  // spellings below (every step quoted, StoredPresentedName) find a name; the typed fallback is for a miss or a
  // database that is not native. (OLD: "the engine still folds too, which is idempotent on a folded name.")
  auto prepared = scratchbird::parsers::name_resolution::PrepareSbsqlWireName(
      presented_name, quoted, object_class);
  // SB_PARSER_NAME_LIST (Part B S4): on a native served database the parser compares the engine's LISTED names with its
  // own rules and sends the matched entries' stored spellings; anything else (not native, a miss) sends the typed name.
  if (const auto stored = impl_->ResolveByList(session, presented_name, quoted, object_class)) {
    auto from_list = scratchbird::parsers::name_resolution::PrepareSbsqlWireName(*stored, false, object_class);
    from_list.original = std::string(presented_name);
    from_list.rewritten = from_list.presented_name != from_list.original;
    prepared = std::move(from_list);
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
                             scratchbird::server::sbps::MessageType::kResolveNameRequest),
                         session);
  frame.header.payload_schema_id = require_relation_descriptor
      ? scratchbird::server::sbps::kSchemaResolveNameRequestV3
      : scratchbird::server::sbps::kSchemaResolveNameRequestV1;
  frame.payload = require_relation_descriptor
      ? ipc::EncodeResolveNameRequestPayloadV3(
            session, prepared.presented_name, prepared.quoted, object_class,
            config, transaction, 0x01u)
      : EncodeResolveNamePayload(session, prepared.presented_name,
                                 prepared.quoted, object_class, config);
  const auto encoded = scratchbird::server::ResolveNamePublicFrameForEmbedded(
      frame, impl_->State(), &impl_->Registry());
  const auto decoded = scratchbird::server::sbps::DecodeFrameBytes(
      encoded, static_cast<std::uint32_t>(64u * 1024u * 1024u));
  if (!decoded.ok() ||
      decoded.frame->header.request_uuid != frame.header.request_uuid ||
      decoded.frame->header.message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kResolveNameResult)) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.NAME_RESULT_INVALID",
        "ERROR",
        "The embedded public name response frame is malformed.",
        "sbp_sbsql.embedded"));
    return result;
  }
  if ((decoded.frame->header.flags & scratchbird::server::sbps::kFlagError) != 0) {
    // An error payload is a message vector, never a successful V3 relation
    // projection. Preserve the owning server/engine diagnostic and its fields.
    if (!ipc::DecodeDiagnosticFrame(encoded, &result.messages)) {
      AddDiagnostic(&result.messages, "PARSER_SERVER_IPC.NAME_RESULT_INVALID",
                    "The embedded public name diagnostic frame is malformed.");
    }
    return result;
  }
  const auto expected_schema = require_relation_descriptor
      ? scratchbird::server::sbps::kSchemaResolveNameResultV3
      : scratchbird::server::sbps::kSchemaResolveNameResultV1;
  if (decoded.frame->header.payload_schema_id != expected_schema) {
    AddDiagnostic(&result.messages, "PARSER_SERVER_IPC.NAME_RESULT_INVALID",
                  "The embedded public name response schema is invalid.");
    return result;
  }
  if (require_relation_descriptor) {
    ipc::PublicNameResolutionResult projected;
    ipc::DecodeResolveNameResultPayloadV3(decoded.frame->payload, true,
                                          &projected);
    projected.canonical_name =
        prepared.RestoreEcho(std::move(projected.canonical_name));
    return projected;
  }
  auto resolved = DecodePublicNamePayload(decoded.frame->payload, "resolved");
  resolved.canonical_name =
      prepared.RestoreEcho(std::move(resolved.canonical_name));
  return resolved;
#else
  (void)session;
  (void)presented_name;
  (void)quoted;
  (void)object_class;
  (void)config;
  result.messages.diagnostics.push_back(MakeDiagnostic(
      "SBSQL.EMBEDDED.UNAVAILABLE",
      "ERROR",
      "embedded engine support is not linked into this SBsql parser build",
      "sbp_sbsql.embedded"));
  return result;
#endif
}

std::vector<PublicNameResolutionResult>
EmbeddedEngineClient::ResolveRelationDescriptorsPublic(
    const SessionContext& session,
    const std::vector<ipc::PublicRelationResolutionRequest>& requests,
    const ParserConfig& config) {
  std::vector<PublicNameResolutionResult> results;
  results.reserve(requests.size());
  // Each request still crosses the exact production V3 frame codec and server
  // admission path. The engine-side statement metadata view is immutable and
  // generation-keyed, so all members borrow one validated transaction/MGA
  // cohort without introducing parser-owned descriptor authority.
  for (const auto& request : requests) {
    results.push_back(ResolveNamePublic(session,
                                        request.presented_name,
                                        request.quoted,
                                        request.object_class,
                                        config));
  }
  return results;
}

PublicNameResolutionResult EmbeddedEngineClient::RenderUuidPublic(
    const SessionContext& session,
    const scratchbird::core::platform::Uuid& object_uuid) {
  PublicNameResolutionResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  auto frame = BaseFrame(static_cast<std::uint16_t>(
                             scratchbird::server::sbps::MessageType::kRenderUuidRequest),
                         session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaRenderUuidRequestV1;
  frame.payload = EncodeRenderUuidPayload(object_uuid);
  const auto encoded =
      scratchbird::server::RenderUuidPublicFrameForEmbedded(frame, &impl_->Registry());
  const auto decoded = scratchbird::server::sbps::DecodeFrameBytes(
      encoded, static_cast<std::uint32_t>(64u * 1024u * 1024u));
  if (!decoded.ok()) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.NAME_RESULT_INVALID",
        "ERROR",
        "The embedded UUID-rendering response frame is malformed.",
        "sbp_sbsql.embedded"));
    return result;
  }
  return DecodePublicNamePayload(decoded.frame->payload, "rendered");
#else
  (void)session;
  (void)object_uuid;
  result.messages.diagnostics.push_back(MakeDiagnostic(
      "SBSQL.EMBEDDED.UNAVAILABLE",
      "ERROR",
      "embedded engine support is not linked into this SBsql parser build",
      "sbp_sbsql.embedded"));
  return result;
#endif
}

ipc::ServerStatementContextResult
EmbeddedEngineClient::AcquireNativeStatementContext(
    const SessionContext& session,
    const ipc::ParserTransactionSelector& transaction) {
  ipc::ServerStatementContextResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (!session.authenticated || !session.transaction_routing_v2_negotiated ||
      !session.relation_descriptor_projection_v3_negotiated ||
      !transaction.present() ||
      session.session_uuid.bytes == std::array<std::uint8_t, 16>{} ||
      session.connection_uuid.bytes == std::array<std::uint8_t, 16>{} ||
      transaction.transaction_uuid.bytes ==
          std::array<std::uint8_t, 16>{}) {
    AddDiagnostic(&result.messages,
                  "PARSER_SERVER_IPC.STATEMENT_CONTEXT_IDENTITY_INVALID",
                  "embedded native statement-context acquisition requires "
                  "an authenticated exact transaction route");
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
                             scratchbird::server::sbps::MessageType::
                                 kAcquireStatementContextRequest),
                         session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaAcquireStatementContextRequestV11;
  frame.payload = ipc::EncodeNativeStatementContextRequestPayloadV11(
      session, transaction);
  const auto operation = scratchbird::server::HandleAcquireStatementContext(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_schema_id !=
          scratchbird::server::sbps::
              kSchemaAcquireStatementContextResultV11 ||
      !ipc::DecodeNativeStatementContextResultPayloadV11(
          operation.payload, &result.context) ||
      result.context.transaction.local_transaction_id !=
          transaction.local_transaction_id ||
      result.context.transaction.transaction_uuid !=
          transaction.transaction_uuid) {
    AddDiagnostic(&result.messages,
                  "PARSER_SERVER_IPC.STATEMENT_CONTEXT_RESULT_INVALID",
                  "the embedded engine-issued native statement context was "
                  "malformed or did not match the requested transaction");
    result.context = {};
    return result;
  }
  result.accepted = true;
#else
  (void)session;
  (void)transaction;
  AddDiagnostic(&result.messages,
                "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerLiteralBindingResult
EmbeddedEngineClient::NegotiateLiteralDescriptors(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_sbln) {
  ipc::ServerLiteralBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (!session.authenticated || canonical_sbln.size() < 128) {
    AddDiagnostic(&result.messages,
                  "SBLR.OPERAND_INVALID",
                  "the embedded literal descriptor request is malformed");
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
                             scratchbird::server::sbps::MessageType::
                                 kNegotiateLiteralDescriptorsRequest),
                         session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::
          kSchemaNegotiateLiteralDescriptorsRequestV1;
  frame.payload = canonical_sbln;
#if defined(SB_EMBEDDED_CLIENT_EXTERNAL_ENGINE_TEST_SEAM)
  impl_->literal_binding_requests.emplace_back(canonical_sbln.begin(), canonical_sbln.end());  // TEST ONLY
#endif
  const auto operation = scratchbird::server::HandleNegotiateLiteralDescriptors(
      &impl_->Registry(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_schema_id !=
      scratchbird::server::sbps::
          kSchemaNegotiateLiteralDescriptorsResultV1) {
    AddDiagnostic(&result.messages,
                  "PARSER_SERVER_IPC.LITERAL_RESULT_SCHEMA_MISMATCH",
                  "the embedded literal negotiation result schema is invalid");
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_sbln;
  AddDiagnostic(&result.messages,
                "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerLiteralBindingResult
EmbeddedEngineClient::IssueContextualTextLiteralProfiles(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_sbtlnr) {
  ipc::ServerLiteralBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (!session.authenticated || canonical_sbtlnr.size() < 410 ||
      canonical_sbtlnr.size() > 65536) {
    AddDiagnostic(&result.messages,
                  "SBLR.OPERAND_INVALID",
                  "the embedded contextual TEXT literal profile request is malformed");
    return result;
  }
  auto frame = BaseFrame(698, session);
  frame.header.stream_id = 1;
  frame.header.payload_schema_id = 7711;
  frame.payload = canonical_sbtlnr;
  const auto operation =
      scratchbird::server::HandleIssueContextualTextLiteralProfiles(
          &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != 699 ||
      operation.response_schema_id != 7712) {
    AddDiagnostic(&result.messages,
                  "PARSER_SERVER_IPC.LITERAL_RESULT_SCHEMA_MISMATCH",
                  "the embedded contextual TEXT literal profile result is invalid");
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_sbtlnr;
  AddDiagnostic(&result.messages,
                "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerLiteralBindingResult EmbeddedEngineClient::FinalizeLiteralBinding(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_sblf) {
  ipc::ServerLiteralBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (!session.authenticated || canonical_sblf.size() < 208) {
    AddDiagnostic(&result.messages,
                  "SBLR.OPERAND_INVALID",
                  "the embedded literal finalization request is malformed");
    return result;
  }
  auto frame = BaseFrame(40, session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaFinalizeLiteralBindingRequestV1;
  frame.payload = canonical_sblf;
#if defined(SB_EMBEDDED_CLIENT_EXTERNAL_ENGINE_TEST_SEAM)
  impl_->literal_binding_requests.emplace_back(canonical_sblf.begin(), canonical_sblf.end());  // TEST ONLY
#endif
  const auto operation = scratchbird::server::HandleFinalizeLiteralBinding(
      &impl_->Registry(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_schema_id !=
      scratchbird::server::sbps::kSchemaFinalizeLiteralBindingResultV1) {
    AddDiagnostic(&result.messages,
                  "PARSER_SERVER_IPC.LITERAL_RESULT_SCHEMA_MISMATCH",
                  "the embedded literal finalization result schema is invalid");
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_sblf;
  AddDiagnostic(&result.messages,
                "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerParameterBindingResult
EmbeddedEngineClient::NegotiateParameterDescriptors(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_sbpr) {
  ipc::ServerParameterBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (!session.authenticated || canonical_sbpr.size() < 136 ||
      canonical_sbpr.size() > 98416) {
    AddDiagnostic(&result.messages,
                  "SBLR.OPERAND_INVALID",
                  "the embedded parameter descriptor request is malformed");
    return result;
  }
  auto frame = BaseFrame(42, session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::
          kSchemaNegotiateParameterDescriptorsRequestV1;
  frame.payload = canonical_sbpr;
  const auto operation =
      scratchbird::server::HandleNegotiateParameterDescriptors(
          &impl_->Registry(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != 43 ||
      operation.response_schema_id !=
          scratchbird::server::sbps::
              kSchemaNegotiateParameterDescriptorsResultV1) {
    AddDiagnostic(&result.messages,
                  "PARSER_SERVER_IPC.PARAMETER_RESULT_SCHEMA_MISMATCH",
                  "the embedded parameter negotiation result is invalid");
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_sbpr;
  AddDiagnostic(&result.messages,
                "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerParameterBindingResult
EmbeddedEngineClient::FinalizeParameterBinding(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_sbpf) {
  ipc::ServerParameterBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (!session.authenticated || canonical_sbpf.size() < 280 ||
      canonical_sbpf.size() > 426192) {
    AddDiagnostic(&result.messages,
                  "SBLR.OPERAND_INVALID",
                  "the embedded parameter finalization request is malformed");
    return result;
  }
  auto frame = BaseFrame(44, session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaFinalizeParameterBindingRequestV1;
  frame.payload = canonical_sbpf;
  const auto operation = scratchbird::server::HandleFinalizeParameterBinding(
      &impl_->Registry(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != 45 ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaFinalizeParameterBindingResultV1) {
    AddDiagnostic(&result.messages,
                  "PARSER_SERVER_IPC.PARAMETER_RESULT_SCHEMA_MISMATCH",
                  "the embedded parameter finalization result is invalid");
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_sbpf;
  AddDiagnostic(&result.messages,
                "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::BindStmtPrepare(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::wire::sbps_statement_management::PrepareBindRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::wire::sbps_statement_management::
          DecodePrepareBindRequestV1(canonical_request.data(),
                                     canonical_request.size(), &request,
                                     &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded statement PREPARE bind request is malformed",
                  detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kStmtPrepareBindRequest), session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaStmtPrepareBindRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleBindStmtPrepare(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  scratchbird::wire::sbps_statement_management::PrepareBindAckV1 ack;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kStmtPrepareBindResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaStmtPrepareBindResultV1 ||
      !scratchbird::wire::sbps_statement_management::DecodePrepareBindAckV1(
          operation.payload.data(), operation.payload.size(), &ack, &detail) ||
      ack.authenticated_receipt_uuid != request.authenticated_receipt_uuid ||
      ack.occurrence != request.occurrence ||
      ack.request_evidence_sha256 != request.request_evidence_sha256) {
    result.outcome_unknown = true;
    AddDiagnostic(&result.messages, "MGA.TRANSACTION.STALE",
                  "embedded statement PREPARE bind result is not exactly correlated",
                  detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::CoordinateStmtPrepare(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrStmtPrepareRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrStmtPrepareRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded statement PREPARE request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kStmtPrepareRequest), session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaStmtPrepareRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateStmtPrepare(
      &impl_->Registry(), impl_->State(), frame);
  scratchbird::engine::sblr::SblrStmtPrepareDescriptorV1 descriptor;
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kStmtPrepareResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaStmtPrepareResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrStmtPrepareDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail) ||
      descriptor.statement_receipt_uuid != request.statement_receipt_uuid ||
      descriptor.catalog_generation != request.catalog_generation ||
      descriptor.security_epoch != request.security_epoch ||
      descriptor.resource_epoch != request.resource_epoch) {
    result.outcome_unknown = true;
    AddDiagnostic(&result.messages, "MGA.TRANSACTION.STALE",
                  "embedded statement PREPARE result is not exactly correlated",
                  detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::BindStmtExecuteDirect(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::wire::sbps_statement_management::
      ExecuteDirectBindRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::wire::sbps_statement_management::
          DecodeExecuteDirectBindRequestV1(
              canonical_request.data(), canonical_request.size(), &request,
              &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded statement EXECUTE DIRECT bind request is malformed",
                  detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::
          kStmtExecuteDirectBindRequest),
      session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaStmtExecuteDirectBindRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleBindStmtExecuteDirect(
      &impl_->Registry(), impl_->State(), frame);
  scratchbird::wire::sbps_statement_management::ExecuteDirectBindAckV1 ack;
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kStmtExecuteDirectBindResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaStmtExecuteDirectBindResultV1 ||
      !scratchbird::wire::sbps_statement_management::
          DecodeExecuteDirectBindAckV1(operation.payload.data(),
                                       operation.payload.size(), &ack,
                                       &detail) ||
      ack.authenticated_receipt_uuid != request.authenticated_receipt_uuid ||
      ack.occurrence != request.occurrence ||
      ack.request_evidence_sha256 != request.request_evidence_sha256) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.TRANSACTION.STALE",
        "embedded statement EXECUTE DIRECT bind result is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateDmlDeleteRowsBind(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (!session.authenticated || canonical_request.size() < 48 ||
      canonical_request.size() > 65536) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "the embedded DML DELETE binding request is malformed");
    return result;
  }
  auto frame = BaseFrame(
      static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kCoordinateDmlDeleteRowsBindRequest),
      session);
  frame.header.payload_schema_id = scratchbird::server::sbps::
      kSchemaCoordinateDmlDeleteRowsBindRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::
      HandleCoordinateDmlDeleteRowsBind(&impl_->Registry(),
                                        impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_schema_id != scratchbird::server::sbps::
          kSchemaCoordinateDmlDeleteRowsBindResultV1 ||
      operation.payload.size() != 24) {
    AddDiagnostic(
        &result.messages,
        "PARSER_SERVER_IPC.DML_DELETE_BIND_RESULT_SCHEMA_MISMATCH",
        "the embedded DML DELETE binding result is invalid");
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}
ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateStmtExecuteDirect(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrStmtExecuteDirectRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrStmtExecuteDirectRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded statement EXECUTE DIRECT request is malformed",
                  detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kStmtExecuteDirectRequest),
      session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaStmtExecuteDirectRequestV1;
  frame.payload = canonical_request;
  const auto operation =
      scratchbird::server::HandleCoordinateStmtExecuteDirect(
          &impl_->Registry(), impl_->State(), frame);
  scratchbird::engine::sblr::SblrStmtExecuteDirectDescriptorV1 descriptor;
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kStmtExecuteDirectResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaStmtExecuteDirectResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrStmtExecuteDirectDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail) ||
      descriptor.statement_receipt_uuid != request.statement_receipt_uuid ||
      descriptor.catalog_generation != request.catalog_generation ||
      descriptor.security_epoch != request.security_epoch ||
      descriptor.resource_epoch != request.resource_epoch) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.TRANSACTION.STALE",
        "embedded statement EXECUTE DIRECT result is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::CoordinateStmtExecute(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrStmtExecuteRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrStmtExecuteRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded prepared statement EXECUTE request is malformed",
                  detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kStmtExecuteRequest), session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaStmtExecuteRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateStmtExecute(
      &impl_->Registry(), impl_->State(), frame);
  scratchbird::engine::sblr::SblrStmtExecuteDescriptorV1 descriptor;
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kStmtExecuteResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaStmtExecuteResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrStmtExecuteDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail) ||
      descriptor.statement_receipt_uuid != request.statement_receipt_uuid ||
      descriptor.catalog_generation != request.catalog_generation ||
      descriptor.security_epoch != request.security_epoch ||
      descriptor.resource_epoch != request.resource_epoch) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.TRANSACTION.STALE",
        "embedded prepared statement EXECUTE result is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::BindStmtFree(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::wire::sbps_statement_management::FreeBindRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::wire::sbps_statement_management::DecodeFreeBindRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded statement FREE bind request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kStmtFreeBindRequest), session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaStmtFreeBindRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleBindStmtFree(
      &impl_->Registry(), impl_->State(), frame);
  scratchbird::wire::sbps_statement_management::FreeBindAckV1 ack;
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kStmtFreeBindResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaStmtFreeBindResultV1 ||
      !scratchbird::wire::sbps_statement_management::DecodeFreeBindAckV1(
          operation.payload.data(), operation.payload.size(), &ack, &detail) ||
      ack.authenticated_receipt_uuid != request.authenticated_receipt_uuid ||
      ack.occurrence != request.occurrence ||
      ack.request_evidence_sha256 != request.request_evidence_sha256) {
    result.outcome_unknown = true;
    AddDiagnostic(&result.messages, "MGA.TRANSACTION.STALE",
                  "embedded statement FREE bind result is not exactly correlated",
                  detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::CoordinateStmtFree(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrStmtFreeRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrStmtFreeRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded statement FREE request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kStmtFreeRequest), session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaStmtFreeRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateStmtFree(
      &impl_->Registry(), impl_->State(), frame);
  scratchbird::engine::sblr::SblrStmtFreeDescriptorV1 descriptor;
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kStmtFreeResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaStmtFreeResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrStmtFreeDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail) ||
      descriptor.statement_receipt_uuid != request.statement_receipt_uuid ||
      descriptor.catalog_generation != request.catalog_generation ||
      descriptor.security_epoch != request.security_epoch ||
      descriptor.resource_epoch != request.resource_epoch) {
    result.outcome_unknown = true;
    AddDiagnostic(&result.messages, "MGA.TRANSACTION.STALE",
                  "embedded statement FREE result is not exactly correlated",
                  detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::BindStmtCancel(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::wire::sbps_statement_management::CancelBindRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::wire::sbps_statement_management::DecodeCancelBindRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded statement CANCEL bind request is malformed",
                  detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kStmtCancelBindRequest), session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaStmtCancelBindRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleBindStmtCancel(
      &impl_->Registry(), impl_->State(), frame);
  scratchbird::wire::sbps_statement_management::CancelBindAckV1 ack;
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kStmtCancelBindResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaStmtCancelBindResultV1 ||
      !scratchbird::wire::sbps_statement_management::DecodeCancelBindAckV1(
          operation.payload.data(), operation.payload.size(), &ack, &detail) ||
      ack.authenticated_receipt_uuid != request.authenticated_receipt_uuid ||
      ack.occurrence != request.occurrence || ack.reason != request.reason ||
      ack.mode != request.mode ||
      ack.deadline_monotonic_ns != request.deadline_monotonic_ns ||
      ack.request_evidence_sha256 != request.request_evidence_sha256) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.TRANSACTION.STALE",
        "embedded statement CANCEL bind result is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::CoordinateStmtCancel(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrStmtCancelRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrStmtCancelRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded statement CANCEL request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kStmtCancelRequest), session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaStmtCancelRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateStmtCancel(
      &impl_->Registry(), impl_->State(), frame);
  scratchbird::engine::sblr::SblrStmtCancelDescriptorV1 descriptor;
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kStmtCancelResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaStmtCancelResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrStmtCancelDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail)) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.TRANSACTION.STALE",
        "embedded statement CANCEL result is not exactly correlated", detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::BindParameterBind(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::wire::sbps_statement_management::ParameterBindRequestV1
      request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::wire::sbps_statement_management::
          DecodeParameterBindRequestV1(canonical_request.data(),
                                       canonical_request.size(), &request,
                                       &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded parameter bind demand is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kParameterBindPrivateRequest),
      session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaParameterBindPrivateRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleBindParameterBind(
      &impl_->Registry(), impl_->State(), frame);
  scratchbird::engine::sblr::SblrParameterBindDescriptorV1 descriptor;
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kParameterBindPrivateResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaParameterBindPrivateResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrParameterBindDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail) ||
      descriptor.statement_receipt_uuid !=
          request.authenticated_receipt_uuid ||
      descriptor.prepared_statement_uuid !=
          request.prepared_statement_uuid ||
      descriptor.parameter_set_uuid != request.parameter_set_uuid ||
      descriptor.canonical_value_vector != request.canonical_value_vector) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.TRANSACTION.STALE",
        "embedded parameter bind descriptor is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateParameterBind(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrParameterBindRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrParameterBindRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded parameter bind request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kParameterBindRequest),
      session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaParameterBindRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateParameterBind(
      &impl_->Registry(), impl_->State(), frame);
  scratchbird::engine::sblr::SblrParameterBindDescriptorV1 descriptor;
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kParameterBindResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaParameterBindResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrParameterBindDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail) ||
      descriptor.statement_receipt_uuid != request.statement_receipt_uuid ||
      descriptor.catalog_generation != request.catalog_generation ||
      descriptor.security_epoch != request.security_epoch ||
      descriptor.resource_epoch != request.resource_epoch) {
    result.outcome_unknown = true;
    AddDiagnostic(&result.messages, "MGA.TRANSACTION.STALE",
                  "embedded parameter bind result is not exactly correlated",
                  detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::CoordinateResultPage(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrResultPageRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrResultPageRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded result page request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kResultPageRequest), session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaResultPageRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateResultPage(
      &impl_->Registry(), impl_->State(), frame);
  scratchbird::engine::sblr::SblrResultPageDescriptorV1 descriptor;
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kResultPageResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaResultPageResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrResultPageDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail) ||
      descriptor.statement_receipt_uuid != request.statement_receipt_uuid) {
    result.outcome_unknown = true;
    AddDiagnostic(&result.messages, "MGA.TRANSACTION.STALE",
                  "embedded result page descriptor is not exactly correlated",
                  detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::BindQueryExplain(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::wire::sbps_statement_management::QueryExplainBindRequestV1
      request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::wire::sbps_statement_management::
          DecodeQueryExplainBindRequestV1(
              canonical_request.data(), canonical_request.size(), &request,
              &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded query EXPLAIN bind request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kQueryExplainBindRequest),
                         session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaQueryExplainBindRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleBindQueryExplain(
      &impl_->Registry(), impl_->State(), frame);
  scratchbird::wire::sbps_statement_management::QueryExplainBindAckV1 ack;
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kQueryExplainBindResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaQueryExplainBindResultV1 ||
      !scratchbird::wire::sbps_statement_management::
          DecodeQueryExplainBindAckV1(operation.payload.data(),
                                      operation.payload.size(), &ack,
                                      &detail) ||
      ack.authenticated_receipt_uuid != request.authenticated_receipt_uuid ||
      ack.occurrence != request.occurrence ||
      ack.canonical_query_sblr_sha256 !=
          request.canonical_container_sha256 ||
      ack.request_evidence_sha256 != request.request_evidence_sha256) {
    result.outcome_unknown = true;
    AddDiagnostic(&result.messages, "MGA.TRANSACTION.STALE",
                  "embedded query EXPLAIN bind result is not exactly correlated",
                  detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::CoordinateQueryExplain(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrQueryExplainRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrQueryExplainRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded query EXPLAIN request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kQueryExplainRequest), session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaQueryExplainRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateQueryExplain(
      &impl_->Registry(), impl_->State(), frame);
  scratchbird::engine::sblr::SblrQueryExplainDescriptorV1 descriptor;
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kQueryExplainResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaQueryExplainResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrQueryExplainDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail) ||
      descriptor.statement_receipt_uuid != request.statement_receipt_uuid ||
      descriptor.catalog_generation != request.catalog_generation ||
      descriptor.resource_budget_generation != request.resource_epoch) {
    result.outcome_unknown = true;
    AddDiagnostic(&result.messages, "MGA.TRANSACTION.STALE",
                  "embedded query EXPLAIN descriptor is not exactly correlated",
                  detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::BindNameResolve(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::wire::sbps_statement_management::NameResolveBindRequestV1
      request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::wire::sbps_statement_management::
          DecodeNameResolveBindRequestV1(canonical_request.data(),
                                         canonical_request.size(), &request,
                                         &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded name-resolution bind request is malformed",
                  detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kNameResolveBindRequest),
                         session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaNameResolveBindRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleBindNameResolve(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  scratchbird::wire::sbps_statement_management::NameResolveBindAckV1 ack;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kNameResolveBindResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaNameResolveBindResultV1 ||
      !scratchbird::wire::sbps_statement_management::
          DecodeNameResolveBindAckV1(operation.payload.data(),
                                     operation.payload.size(), &ack,
                                     &detail) ||
      ack.authenticated_receipt_uuid != request.authenticated_receipt_uuid ||
      ack.occurrence != request.occurrence ||
      ack.request_evidence_sha256 != request.request_evidence_sha256) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.TRANSACTION.STALE",
        "embedded name-resolution bind result is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::CoordinateNameResolve(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrNameResolveRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrNameResolveRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded name-resolution request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kNameResolveRequest), session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaNameResolveRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateNameResolve(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  scratchbird::engine::sblr::SblrNameResolveDescriptorV1 descriptor;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kNameResolveResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaNameResolveResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrNameResolveDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail) ||
      descriptor.statement_receipt_uuid != request.statement_receipt_uuid ||
      descriptor.catalog_generation != request.catalog_generation ||
      descriptor.security_epoch != request.security_epoch ||
      descriptor.resource_epoch != request.resource_epoch) {
    result.outcome_unknown = true;
    AddDiagnostic(&result.messages, "MGA.TRANSACTION.STALE",
                  "embedded name-resolution descriptor is not exactly correlated",
                  detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateCatalogIntrospect(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrCatalogIntrospectRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrCatalogIntrospectRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded catalog-introspection request is malformed",
                  detail);
    return result;
  }
  auto frame = BaseFrame(
      static_cast<std::uint16_t>(scratchbird::server::sbps::MessageType::
                                     kCoordinateCatalogIntrospectRequest),
      session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaCoordinateCatalogIntrospectRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateCatalogIntrospect(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  scratchbird::engine::sblr::SblrCatalogIntrospectDescriptorV1 descriptor;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kCoordinateCatalogIntrospectResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaCoordinateCatalogIntrospectResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrCatalogIntrospectDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail, false) ||
      descriptor.object_kind != scratchbird::engine::sblr::
                                    kSblrCatalogIntrospectObjectKindTableV1 ||
      descriptor.profile != scratchbird::engine::sblr::
                                kSblrCatalogIntrospectProfileShowObjectDetailV1 ||
      descriptor.flags != scratchbird::engine::sblr::
                              kSblrCatalogIntrospectDetailFlagV1) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.TRANSACTION.STALE",
        "embedded catalog-introspection descriptor is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateDdlCreateSchema(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  namespace ddl = scratchbird::engine::sblr;
  ddl::SblrDdlCreateSchemaRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !ddl::DecodeSblrDdlCreateSchemaRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "embedded CREATE SCHEMA request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(
      static_cast<std::uint16_t>(scratchbird::server::sbps::MessageType::
                                     kCoordinateDdlCreateSchemaRequest),
      session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaCoordinateDdlCreateSchemaRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateDdlCreateSchema(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  ddl::SblrDdlCreateSchemaDescriptorV1 descriptor;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kCoordinateDdlCreateSchemaResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaCoordinateDdlCreateSchemaResultV1 ||
      !ddl::DecodeSblrDdlCreateSchemaDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail, false) ||
      descriptor.receipt != request.receipt ||
      descriptor.occurrence != request.occurrence ||
      descriptor.schema_occurrence != request.schema_occurrence ||
      descriptor.syntax_demand_sha256 != request.evidence) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded CREATE SCHEMA descriptor is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateSecurityAlterPolicy(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  namespace security = scratchbird::engine::sblr;
  security::SblrSecAlterPolicyRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !security::DecodeSblrSecAlterPolicyRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded ACTIVATE POLICY request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(
      static_cast<std::uint16_t>(scratchbird::server::sbps::MessageType::
                                     kSecurityAlterPolicyBindRequest),
      session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaSecurityAlterPolicyBindRequestV1;
  frame.payload = canonical_request;
  const auto operation =
      scratchbird::server::HandleCoordinateSecurityAlterPolicy(
          &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  security::SblrSecAlterPolicyDescriptorV1 descriptor;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kSecurityAlterPolicyBindResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaSecurityAlterPolicyBindResultV1 ||
      !security::DecodeSblrSecAlterPolicyDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail, false) ||
      descriptor.receipt != request.receipt ||
      descriptor.occurrence != request.occurrence ||
      descriptor.policy_occurrence != request.policy_occurrence ||
      descriptor.action != request.command_identity ||
      descriptor.syntax_demand_sha256 != request.evidence) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded ACTIVATE POLICY descriptor is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateDdlCreateProcedure(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  namespace ddl = scratchbird::engine::sblr;
  std::string detail;
  const bool request_is_v3 = canonical_request.size() >= 6 &&
                             canonical_request[4] == 3 &&
                             canonical_request[5] == 0;
  ddl::SblrDdlCreateProcedureBindRequestV2 request_v2;
  ddl::SblrDdlCreateProcedureBindRequestV3 request_v3;
  const bool request_valid = request_is_v3
      ? ddl::DecodeSblrDdlCreateProcedureBindRequestV3(
            canonical_request.data(), canonical_request.size(), &request_v3,
            &detail)
      : ddl::DecodeSblrDdlCreateProcedureBindRequestV2(
            canonical_request.data(), canonical_request.size(), &request_v2,
            &detail);
  if (!session.authenticated || !request_valid) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "embedded CREATE PROCEDURE request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(
      static_cast<std::uint16_t>(scratchbird::server::sbps::MessageType::
                                     kCoordinateDdlCreateProcedureRequest),
      session);
  frame.header.payload_schema_id = scratchbird::server::sbps::
      kSchemaCoordinateDdlCreateProcedureRequestV1;
  frame.payload = canonical_request;
  const auto operation =
      scratchbird::server::HandleCoordinateDdlCreateProcedure(
          &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  ddl::SblrDdlCreateProcedureDescriptorV1 descriptor;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kCoordinateDdlCreateProcedureResult) ||
      operation.response_schema_id != scratchbird::server::sbps::
          kSchemaCoordinateDdlCreateProcedureResultV1 ||
      !ddl::DecodeSblrDdlCreateProcedureDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail, false) ||
      !std::equal((request_is_v3 ? request_v3.receipt : request_v2.receipt).begin(),
                  (request_is_v3 ? request_v3.receipt : request_v2.receipt).end(),
                  descriptor.body.begin()) ||
      descriptor.availability == 0) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded CREATE PROCEDURE descriptor is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateProcedureInvoke(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  namespace procedure = scratchbird::engine::sblr;
  std::string detail;
  const bool request_is_v3 = canonical_request.size() >= 6 &&
                             canonical_request[4] == 3 &&
                             canonical_request[5] == 0;
  procedure::SblrProcedureInvokeBindRequestV2 request_v2;
  procedure::SblrProcedureInvokeBindRequestV3 request_v3;
  const bool request_valid = request_is_v3
      ? procedure::DecodeSblrProcedureInvokeBindRequestV3(
            canonical_request.data(), canonical_request.size(), &request_v3,
            &detail)
      : procedure::DecodeSblrProcedureInvokeBindRequestV2(
            canonical_request.data(), canonical_request.size(), &request_v2,
            &detail);
  if (!session.authenticated || !request_valid) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "embedded PROCEDURE INVOKE request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(
      static_cast<std::uint16_t>(scratchbird::server::sbps::MessageType::
                                     kCoordinateProcedureInvokeRequest),
      session);
  frame.header.payload_schema_id = scratchbird::server::sbps::
      kSchemaCoordinateProcedureInvokeRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateProcedureInvoke(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  procedure::SblrProcedureInvokeDescriptorV1 descriptor;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kCoordinateProcedureInvokeResult) ||
      operation.response_schema_id != scratchbird::server::sbps::
          kSchemaCoordinateProcedureInvokeResultV1 ||
      !procedure::DecodeSblrProcedureInvokeDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail, false) ||
      descriptor.availability == 0) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded PROCEDURE INVOKE descriptor is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateDdlCreateTrigger(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  namespace ddl = scratchbird::engine::sblr;
  ddl::SblrDdlCreateTriggerRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !ddl::DecodeSblrDdlCreateTriggerRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "embedded CREATE TRIGGER request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(
      static_cast<std::uint16_t>(scratchbird::server::sbps::MessageType::
                                     kCoordinateDdlCreateTriggerRequest),
      session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaCoordinateDdlCreateTriggerRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateDdlCreateTrigger(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  ddl::SblrDdlCreateTriggerDescriptorV1 descriptor;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kCoordinateDdlCreateTriggerResult) ||
      operation.response_schema_id != scratchbird::server::sbps::
          kSchemaCoordinateDdlCreateTriggerResultV1 ||
      !ddl::DecodeSblrDdlCreateTriggerDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail, false) ||
      descriptor.receipt != request.receipt ||
      descriptor.occurrence != request.occurrence ||
      descriptor.trigger_occurrence != request.trigger_occurrence ||
      descriptor.timing != request.timing || descriptor.event != request.event ||
      descriptor.scope != request.scope ||
      descriptor.target_kind != request.target_kind ||
      descriptor.body_profile != request.body_profile ||
      descriptor.position != request.position ||
      descriptor.security_mode != request.security_mode ||
      descriptor.image_mode != request.image_mode ||
      descriptor.execution_mode != request.execution_mode ||
      descriptor.enabled_state != request.enabled_state ||
      descriptor.recursion_mode != request.recursion_mode ||
      descriptor.syntax_demand_sha256 != request.evidence) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded CREATE TRIGGER descriptor is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateDdlAlterTrigger(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  namespace ddl = scratchbird::engine::sblr;
  ddl::SblrDdlAlterTriggerRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !ddl::DecodeSblrDdlAlterTriggerRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "embedded ALTER TRIGGER request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(
      static_cast<std::uint16_t>(scratchbird::server::sbps::MessageType::
                                     kCoordinateDdlAlterTriggerRequest),
      session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaCoordinateDdlAlterTriggerRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateDdlAlterTrigger(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  ddl::SblrDdlAlterTriggerDescriptorV1 descriptor;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kCoordinateDdlAlterTriggerResult) ||
      operation.response_schema_id != scratchbird::server::sbps::
          kSchemaCoordinateDdlAlterTriggerResultV1 ||
      !ddl::DecodeSblrDdlAlterTriggerDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail, false) ||
      descriptor.receipt != request.receipt ||
      descriptor.occurrence != request.occurrence ||
      descriptor.trigger_occurrence != request.trigger_occurrence ||
      descriptor.action_mask != request.action_mask ||
      descriptor.enabled_state != request.enabled_state ||
      descriptor.position != request.position ||
      descriptor.security_mode != request.security_mode ||
      descriptor.failure_policy != request.failure_policy ||
      descriptor.syntax_demand_sha256 != request.evidence) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded ALTER TRIGGER descriptor is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateDdlDropTrigger(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  namespace ddl = scratchbird::engine::sblr;
  ddl::SblrDdlDropTriggerRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !ddl::DecodeSblrDdlDropTriggerRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "embedded DROP TRIGGER request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(
      static_cast<std::uint16_t>(scratchbird::server::sbps::MessageType::
                                     kCoordinateDdlDropTriggerRequest),
      session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaCoordinateDdlDropTriggerRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateDdlDropTrigger(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  ddl::SblrDdlDropTriggerDescriptorV1 descriptor;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kCoordinateDdlDropTriggerResult) ||
      operation.response_schema_id != scratchbird::server::sbps::
          kSchemaCoordinateDdlDropTriggerResultV1 ||
      !ddl::DecodeSblrDdlDropTriggerDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail, false) ||
      descriptor.receipt != request.receipt ||
      descriptor.occurrence != request.occurrence ||
      descriptor.trigger_occurrence != request.trigger_occurrence ||
      descriptor.dependency_mode != request.dependency_mode ||
      descriptor.syntax_demand_sha256 != request.evidence) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded DROP TRIGGER descriptor is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::RecoverDdlCreateSchema(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  namespace ddl = scratchbird::engine::sblr;
  ddl::SblrDdlCreateSchemaRecoveryRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !ddl::DecodeSblrDdlCreateSchemaRecoveryRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "embedded CREATE SCHEMA recovery request is malformed",
                  detail);
    return result;
  }
  auto frame = BaseFrame(
      static_cast<std::uint16_t>(scratchbird::server::sbps::MessageType::
                                     kDdlCreateSchemaRecoveryRequest),
      session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaDdlCreateSchemaRecoveryRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleRecoverDdlCreateSchema(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  ddl::SblrDdlCreateSchemaResultV1 terminal;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kDdlCreateSchemaRecoveryResult) ||
      operation.response_schema_id != scratchbird::server::sbps::
          kSchemaDdlCreateSchemaRecoveryResultV1 ||
      !ddl::DecodeSblrDdlCreateSchemaResultV1(
          operation.payload.data(), operation.payload.size(), &terminal,
          &detail) ||
      terminal.receipt != request.operand_descriptor.receipt ||
      terminal.schema_uuid != request.operand_descriptor.schema_uuid ||
      terminal.database_uuid != request.operand_descriptor.database_uuid ||
      terminal.owning_transaction_uuid !=
          request.operand_descriptor.owning_transaction_uuid ||
      terminal.owning_local_transaction_id !=
          request.operand_descriptor.owning_local_transaction_id ||
      terminal.descriptor_evidence_sha256 !=
          request.operand_descriptor.evidence ||
      terminal.availability != request.operand_descriptor.availability ||
      ddl::EncodeSblrDdlCreateSchemaResultV1(terminal) != operation.payload) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded CREATE SCHEMA recovery result is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::BindParseText(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::wire::sbps_statement_management::ParseTextBindRequestV1
      request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::wire::sbps_statement_management::
          DecodeParseTextBindRequestV1(canonical_request.data(),
                                       canonical_request.size(), &request,
                                       &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded PARSE TEXT bind request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kParseTextBindRequest),
                         session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaParseTextBindRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleBindParseText(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  scratchbird::wire::sbps_statement_management::ParseTextBindAckV1 ack;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kParseTextBindResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaParseTextBindResultV1 ||
      !scratchbird::wire::sbps_statement_management::
          DecodeParseTextBindAckV1(operation.payload.data(),
                                   operation.payload.size(), &ack, &detail) ||
      ack.authenticated_receipt_uuid != request.authenticated_receipt_uuid ||
      ack.occurrence != request.occurrence ||
      ack.canonical_input_sha256 != request.canonical_input_sha256 ||
      ack.request_evidence_sha256 != request.request_evidence_sha256) {
    result.outcome_unknown = true;
    AddDiagnostic(&result.messages, "MGA.AUTHORITY_MISMATCH",
                  "embedded PARSE TEXT bind result is not exactly correlated",
                  detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::CoordinateParseText(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrParseTextRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrParseTextRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded PARSE TEXT request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kParseTextRequest), session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaParseTextRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateParseText(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  scratchbird::engine::sblr::SblrParseTextDescriptorV1 descriptor;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kParseTextResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaParseTextResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrParseTextDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail) ||
      descriptor.statement_receipt_uuid != request.statement_receipt_uuid ||
      descriptor.catalog_generation != request.catalog_generation ||
      descriptor.security_epoch != request.security_epoch ||
      descriptor.resource_epoch != request.resource_epoch) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded PARSE TEXT descriptor is not exactly correlated", detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::BindCatalogEpochCheck(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::wire::sbps_statement_management::
      CatalogEpochCheckBindRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::wire::sbps_statement_management::
          DecodeCatalogEpochCheckBindRequestV1(
              canonical_request.data(), canonical_request.size(), &request,
              &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "embedded CATALOG EPOCH CHECK bind request is malformed",
                  detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kCatalogEpochCheckBindRequest),
                         session);
  frame.header.payload_schema_id = scratchbird::server::sbps::
      kSchemaCatalogEpochCheckBindRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleBindCatalogEpochCheck(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  scratchbird::wire::sbps_statement_management::
      CatalogEpochCheckBindAckV1 ack;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kCatalogEpochCheckBindResult) ||
      operation.response_schema_id != scratchbird::server::sbps::
          kSchemaCatalogEpochCheckBindResultV1 ||
      !scratchbird::wire::sbps_statement_management::
          DecodeCatalogEpochCheckBindAckV1(
              operation.payload.data(), operation.payload.size(), &ack,
              &detail) ||
      ack.authenticated_receipt_uuid != request.authenticated_receipt_uuid ||
      ack.occurrence != request.occurrence ||
      ack.request_evidence_sha256 != request.request_evidence_sha256) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded CATALOG EPOCH CHECK bind result is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateCatalogEpochCheck(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrCatalogEpochCheckRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrCatalogEpochCheckRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "embedded CATALOG EPOCH CHECK request is malformed",
                  detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kCatalogEpochCheckRequest),
                         session);
  frame.header.payload_schema_id = scratchbird::server::sbps::
      kSchemaCatalogEpochCheckRequestV1;
  frame.payload = canonical_request;
  const auto operation =
      scratchbird::server::HandleCoordinateCatalogEpochCheck(
          &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  scratchbird::engine::sblr::SblrCatalogEpochCheckDescriptorV1 descriptor;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kCatalogEpochCheckResult) ||
      operation.response_schema_id != scratchbird::server::sbps::
          kSchemaCatalogEpochCheckResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrCatalogEpochCheckDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail) ||
      descriptor.object_scoped != request.object_scoped ||
      descriptor.statement_receipt_uuid != request.statement_receipt_uuid ||
      descriptor.requested_catalog_generation != request.catalog_generation ||
      descriptor.security_epoch != request.security_epoch ||
      descriptor.resource_epoch != request.resource_epoch) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded CATALOG EPOCH CHECK descriptor is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::BindDatabaseAttach(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::wire::sbps_statement_management::
      DatabaseAttachBindRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::wire::sbps_statement_management::
          DecodeDatabaseAttachBindRequestV1(
              canonical_request.data(), canonical_request.size(), &request,
              &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "embedded DATABASE ATTACH bind request is malformed",
                  detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kDatabaseAttachBindRequest),
                         session);
  frame.header.payload_schema_id = scratchbird::server::sbps::
      kSchemaDatabaseAttachBindRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleBindDatabaseAttach(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  scratchbird::wire::sbps_statement_management::DatabaseAttachBindAckV1 ack;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kDatabaseAttachBindResult) ||
      operation.response_schema_id != scratchbird::server::sbps::
          kSchemaDatabaseAttachBindResultV1 ||
      !scratchbird::wire::sbps_statement_management::
          DecodeDatabaseAttachBindAckV1(
              operation.payload.data(), operation.payload.size(), &ack,
              &detail) ||
      ack.authenticated_receipt_uuid != request.authenticated_receipt_uuid ||
      ack.occurrence != request.occurrence ||
      ack.request_evidence_sha256 != request.request_evidence_sha256) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded DATABASE ATTACH bind result is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::RetainSourceArtifact(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrSourceArtifactRetainRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrSourceArtifactRetainRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "embedded source-artifact retain request is malformed",
                  detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kSourceArtifactRetainRequest),
                         session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaSourceArtifactRetainRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleRetainSourceArtifact(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  scratchbird::engine::sblr::SblrSourceArtifactRetainAckV1 ack;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kSourceArtifactRetainResult) ||
      operation.response_schema_id != scratchbird::server::sbps::
          kSchemaSourceArtifactRetainResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrSourceArtifactRetainAckV1(
          operation.payload.data(), operation.payload.size(), &ack,
          &detail) ||
      ack.authenticated_receipt_uuid != request.authenticated_receipt_uuid ||
      ack.sblr_envelope_uuid != request.sblr_envelope_uuid ||
      ack.artifact_uuid != request.artifact_uuid ||
      ack.declared_size != request.declared_size ||
      ack.crc32c != request.crc32c ||
      ack.redaction_class != request.redaction_class ||
      ack.decompile_policy != request.decompile_policy ||
      ack.artifact_sha256 != request.artifact_sha256 ||
      ack.retention_generation == 0) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded source-artifact retain result is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateDatabaseAttach(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrDatabaseAttachRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrDatabaseAttachRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "embedded DATABASE ATTACH request is malformed", detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kDatabaseAttachRequest),
                         session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaDatabaseAttachRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateDatabaseAttach(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  scratchbird::engine::sblr::SblrDatabaseAttachDescriptorV1 descriptor;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::kDatabaseAttachResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaDatabaseAttachResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrDatabaseAttachDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail) ||
      descriptor.statement_receipt_uuid != request.statement_receipt_uuid ||
      descriptor.catalog_generation != request.catalog_generation) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded DATABASE ATTACH descriptor is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateOptimizerStatsRead(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrOptimizerStatsReadRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrOptimizerStatsReadRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded optimizer statistics request is malformed",
                  detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kOptimizerStatsReadRequest),
      session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaOptimizerStatsReadRequestV1;
  frame.payload = canonical_request;
  const auto operation =
      scratchbird::server::HandleCoordinateOptimizerStatsRead(
          &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  scratchbird::engine::sblr::SblrOptimizerStatsReadDescriptorV1 descriptor;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kOptimizerStatsReadResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaOptimizerStatsReadResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrOptimizerStatsReadDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail) ||
      descriptor.statement_receipt_uuid != request.statement_receipt_uuid ||
      descriptor.catalog_generation != request.catalog_generation ||
      descriptor.security_epoch != request.security_epoch ||
      descriptor.resource_epoch != request.resource_epoch) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded optimizer statistics descriptor is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateOptimizerStatsDrop(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  scratchbird::engine::sblr::SblrOptimizerStatsDropRequestV1 request;
  std::string detail;
  if (!session.authenticated ||
      !scratchbird::engine::sblr::DecodeSblrOptimizerStatsDropRequestV1(
          canonical_request.data(), canonical_request.size(), &request,
          &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND.INVALID",
                  "embedded optimizer statistics drop request is malformed",
                  detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
      scratchbird::server::sbps::MessageType::kOptimizerStatsDropRequest),
      session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaOptimizerStatsDropRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::
      HandleCoordinateOptimizerStatsDrop(&impl_->Registry(),
                                         impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  scratchbird::engine::sblr::SblrOptimizerStatsDropDescriptorV1 descriptor;
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kOptimizerStatsDropResult) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaOptimizerStatsDropResultV1 ||
      !scratchbird::engine::sblr::DecodeSblrOptimizerStatsDropDescriptorV1(
          operation.payload.data(), operation.payload.size(), &descriptor,
          &detail) ||
      descriptor.statement_receipt_uuid != request.statement_receipt_uuid ||
      descriptor.catalog_generation != request.catalog_generation ||
      descriptor.security_epoch != request.security_epoch ||
      descriptor.resource_epoch != request.resource_epoch) {
    result.outcome_unknown = true;
    AddDiagnostic(
        &result.messages, "MGA.AUTHORITY_MISMATCH",
        "embedded optimizer statistics drop descriptor is not exactly correlated",
        detail);
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerBulkImportBindResult EmbeddedEngineClient::BindBulkImportStream(
    const SessionContext& session,
    const scratchbird::wire::sbps_bulk_import::Bind& bind) {
  ipc::ServerBulkImportBindResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (!session.authenticated) {
    AddDiagnostic(&result.messages, "SECURITY.ACCESS_DENIED",
                  "embedded bulk import bind requires authentication");
    return result;
  }
  std::vector<std::uint8_t> payload;
  std::string detail;
  if (!scratchbird::wire::sbps_bulk_import::EncodeBind(bind, &payload, &detail)) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  detail.empty() ? "embedded bulk import bind is malformed" : detail);
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(scratchbird::server::sbps::MessageType::kBulkImportStreamBind), session);
  frame.header.payload_schema_id = scratchbird::server::sbps::kSchemaBulkImportStreamBindV1;
  frame.payload = std::move(payload);
  const auto operation = scratchbird::server::HandleBindBulkImportStream(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type !=
          static_cast<std::uint16_t>(
              scratchbird::server::sbps::MessageType::kBulkImportStreamBindAck) ||
      operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaBulkImportStreamBindAckV1) {
    result.outcome_unknown = true;
    AddDiagnostic(&result.messages, "BULK.IMPORT.RECOVERY_CONFLICT",
                  "embedded bulk import bind response is not exactly correlated");
    return result;
  }
  if (!scratchbird::wire::sbps_bulk_import::DecodeBindAck(
          operation.payload.data(), operation.payload.size(), &result.binding, &detail) ||
      result.binding.authenticated_receipt_uuid != bind.authenticated_receipt_uuid ||
      result.binding.structural_occurrence != bind.structural_occurrence ||
      result.binding.import_occurrence != bind.import_occurrence ||
      result.binding.syntax_demand_sha256 != bind.syntax_demand_sha256) {
    result.outcome_unknown = true;
    AddDiagnostic(&result.messages, "BULK.IMPORT.RECOVERY_CONFLICT",
                  detail.empty() ? "embedded bulk import bind acknowledgement is invalid" : detail);
    return result;
  }
  result.accepted = true;
#else
  (void)session; (void)bind;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerBulkImportChunkResult EmbeddedEngineClient::AppendBulkImportStream(const SessionContext& session, const scratchbird::wire::sbps_bulk_import::Chunk& chunk) {
  ipc::ServerBulkImportChunkResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  std::vector<std::uint8_t> payload;
  std::string detail;
  if (!session.authenticated || !scratchbird::wire::sbps_bulk_import::EncodeChunk(chunk, &payload, &detail)) { AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID", detail.empty() ? "bulk import chunk is malformed" : detail); return result; }
  auto frame = BaseFrame(static_cast<std::uint16_t>(scratchbird::server::sbps::MessageType::kBulkImportStreamChunk), session); frame.header.payload_schema_id = scratchbird::server::sbps::kSchemaBulkImportStreamChunkV1; frame.payload = std::move(payload);
  const auto operation = scratchbird::server::HandleAppendBulkImportStream(&impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) { AddServerDiagnostics(operation.diagnostics, &result.messages); return result; }
  if (operation.response_message_type != static_cast<std::uint16_t>(scratchbird::server::sbps::MessageType::kBulkImportStreamChunkAck) || operation.response_schema_id != scratchbird::server::sbps::kSchemaBulkImportStreamChunkAckV1) { result.outcome_unknown = true; AddDiagnostic(&result.messages, "BULK.IMPORT.RECOVERY_CONFLICT", "embedded bulk import chunk response is not exactly correlated"); return result; }
  const bool extent_valid =
      chunk.byte_offset <= std::numeric_limits<std::uint64_t>::max() -
                               chunk.chunk_payload.size();
  if (!scratchbird::wire::sbps_bulk_import::DecodeChunkAck(operation.payload.data(), operation.payload.size(), &result.acknowledgement, &detail) || !extent_valid || result.acknowledgement.stream_uuid != chunk.stream_uuid || result.acknowledgement.stream_generation != chunk.stream_generation || result.acknowledgement.accepted_sequence != chunk.chunk_sequence || result.acknowledgement.accepted_total_bytes != chunk.byte_offset + chunk.chunk_payload.size() || result.acknowledgement.accepted_chain_sha256 != chunk.chunk_chain_sha256) { result.outcome_unknown = true; AddDiagnostic(&result.messages, "BULK.IMPORT.RECOVERY_CONFLICT", detail.empty() ? "bulk import chunk acknowledgement is not exactly correlated" : detail); return result; }
  result.accepted = true;
#else
  (void)session; (void)chunk; AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE", "embedded engine support is unavailable");
#endif
  return result;
}

ipc::ServerBulkImportSealResult EmbeddedEngineClient::SealBulkImportStream(const SessionContext& session, const scratchbird::wire::sbps_bulk_import::Seal& seal) {
  ipc::ServerBulkImportSealResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  std::vector<std::uint8_t> payload; std::string detail;
  if (!session.authenticated || !scratchbird::wire::sbps_bulk_import::EncodeSeal(seal, &payload, &detail)) { AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID", detail.empty() ? "bulk import seal is malformed" : detail); return result; }
  auto frame = BaseFrame(static_cast<std::uint16_t>(scratchbird::server::sbps::MessageType::kBulkImportStreamSeal), session); frame.header.payload_schema_id = scratchbird::server::sbps::kSchemaBulkImportStreamSealV1; frame.payload = std::move(payload);
  const auto operation = scratchbird::server::HandleSealBulkImportStream(&impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) { AddServerDiagnostics(operation.diagnostics, &result.messages); return result; }
  if (operation.response_message_type != static_cast<std::uint16_t>(scratchbird::server::sbps::MessageType::kBulkImportStreamSealAck) || operation.response_schema_id != scratchbird::server::sbps::kSchemaBulkImportStreamSealAckV1) { result.outcome_unknown = true; AddDiagnostic(&result.messages, "BULK.IMPORT.RECOVERY_CONFLICT", "embedded bulk import seal response is not exactly correlated"); return result; }
  if (!scratchbird::wire::sbps_bulk_import::DecodeSealAck(operation.payload.data(), operation.payload.size(), &result.acknowledgement, &detail) || result.acknowledgement.stream_uuid != seal.stream_uuid || result.acknowledgement.stream_generation != seal.stream_generation || result.acknowledgement.chunk_count != seal.final_chunk_count || result.acknowledgement.total_stream_bytes != seal.total_stream_bytes || result.acknowledgement.final_chain_sha256 != seal.final_chain_sha256 || result.acknowledgement.content_sha256 != seal.content_sha256) { result.outcome_unknown = true; AddDiagnostic(&result.messages, "BULK.IMPORT.RECOVERY_CONFLICT", detail.empty() ? "bulk import seal acknowledgement is not exactly correlated" : detail); return result; }
  result.accepted = true;
#else
  (void)session; (void)seal; AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE", "embedded engine support is unavailable");
#endif
  return result;
}

ipc::ServerVariableBindingResult EmbeddedEngineClient::CoordinateBulkImportStream(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (!session.authenticated || canonical_request.size() != 64) {
    AddDiagnostic(&result.messages,
                  "SBLR.OPERAND_INVALID",
                  "the embedded bulk import stream request is malformed");
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
                             scratchbird::server::sbps::MessageType::
                                 kCoordinateBulkImportStreamRequest),
                         session);
  frame.header.payload_schema_id =
      scratchbird::server::sbps::kSchemaCoordinateBulkImportStreamRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::HandleCoordinateBulkImportStream(
      &impl_->Registry(), impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_schema_id !=
          scratchbird::server::sbps::kSchemaCoordinateBulkImportStreamResultV1 ||
      operation.payload.size() != 424) {
    result.outcome_unknown = true;
    AddDiagnostic(&result.messages,
                  "PARSER_SERVER_IPC.BULK_IMPORT_STREAM_RESULT_SCHEMA_MISMATCH",
                  "the embedded bulk import stream result is invalid");
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages,
                "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateDmlUpdateRowsBind(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (!session.authenticated || canonical_request.size() < 52 ||
      canonical_request.size() > 65536) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "the embedded DML UPDATE binding request is malformed");
    return result;
  }
  auto frame = BaseFrame(
      static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kCoordinateDmlUpdateRowsBindRequest),
      session);
  frame.header.payload_schema_id = scratchbird::server::sbps::
      kSchemaCoordinateDmlUpdateRowsBindRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::
      HandleCoordinateDmlUpdateRowsBind(&impl_->Registry(),
                                        impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_schema_id != scratchbird::server::sbps::
          kSchemaCoordinateDmlUpdateRowsBindResultV1 ||
      operation.payload.size() != 24) {
    AddDiagnostic(
        &result.messages,
        "PARSER_SERVER_IPC.DML_UPDATE_BIND_RESULT_SCHEMA_MISMATCH",
        "the embedded DML UPDATE binding result is invalid");
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ipc::ServerVariableBindingResult
EmbeddedEngineClient::CoordinateDmlPlanImportRowsBind(
    const SessionContext& session,
    const std::vector<std::uint8_t>& canonical_request) {
  ipc::ServerVariableBindingResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  constexpr std::size_t kRequestHeaderBytes = 120;
  constexpr std::size_t kMappingRecordBytes = 24;
  constexpr std::size_t kMaximumMappings = 262144;
  constexpr std::size_t kMaximumRequestBytes =
      kRequestHeaderBytes + kMaximumMappings * kMappingRecordBytes;
  if (!session.authenticated ||
      canonical_request.size() < kRequestHeaderBytes ||
      canonical_request.size() > kMaximumRequestBytes) {
    AddDiagnostic(&result.messages, "SBLR.OPERAND_INVALID",
                  "the embedded DML plan-import binding request is malformed");
    return result;
  }
  auto frame = BaseFrame(
      static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kCoordinateDmlPlanImportRowsBindRequest),
      session);
  frame.header.payload_schema_id = scratchbird::server::sbps::
      kSchemaCoordinateDmlPlanImportRowsBindRequestV1;
  frame.payload = canonical_request;
  const auto operation = scratchbird::server::
      HandleCoordinateDmlPlanImportRowsBind(&impl_->Registry(),
                                            impl_->State(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.response_message_type != static_cast<std::uint16_t>(
          scratchbird::server::sbps::MessageType::
              kCoordinateDmlPlanImportRowsBindResult) ||
      operation.response_schema_id != scratchbird::server::sbps::
          kSchemaCoordinateDmlPlanImportRowsBindResultV1 ||
      operation.payload.size() != 24) {
    AddDiagnostic(
        &result.messages,
        "PARSER_SERVER_IPC.DML_PLAN_IMPORT_ROWS_BIND_RESULT_SCHEMA_MISMATCH",
        "the embedded DML plan-import binding result is invalid");
    return result;
  }
  result.accepted = true;
  result.canonical_payload = operation.payload;
#else
  (void)session;
  (void)canonical_request;
  AddDiagnostic(&result.messages, "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ServerExecutionResult
EmbeddedEngineClient::ExecuteCanonicalSblrWithDataPacket(
    const SessionContext& session,
    const ipc::ParserStatementContext& statement_context,
    const ipc::ParserCanonicalSblrSubmission& submission,
    const std::vector<std::uint8_t>& data_packet,
    bool cursor_requested) {
  ServerExecutionResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (!session.authenticated || !session.transaction_routing_v2_negotiated ||
      !statement_context.complete() || !submission.complete() ||
      submission.statement_uuid != statement_context.statement_uuid) {
    AddDiagnostic(&result.messages,
                  "PARSER_SERVER_IPC.CANONICAL_STATEMENT_CONTEXT_INVALID",
                  "embedded canonical execution requires the exact acquired "
                  "statement and active transaction context");
    return result;
  }
  std::uint32_t request_schema_id = 0;
  auto payload = ipc::EncodeCanonicalExecuteRequestPayload(
      session, statement_context, submission, data_packet, cursor_requested,
      &request_schema_id);
  if (payload.empty() || request_schema_id == 0) {
    AddDiagnostic(&result.messages,
                  "PARSER_SERVER_IPC.CANONICAL_STATEMENT_CONTEXT_INVALID",
                  "the embedded canonical execute request could not be encoded");
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
                             scratchbird::server::sbps::MessageType::
                                 kExecuteSblr),
                         session);
  frame.header.payload_schema_id = request_schema_id;
  frame.payload = std::move(payload);
  const auto operation = scratchbird::server::HandleExecuteSblr(
      &impl_->Registry(), impl_->State(), frame);
  const bool decoded_execute = ipc::DecodeCanonicalExecuteResultPayload(
      operation.payload, frame.header.request_uuid, &result,
      &result.messages, statement_context.typed_uuid_diagnostics_negotiated);
#if defined(SB_EMBEDDED_CLIENT_EXTERNAL_ENGINE_TEST_SEAM)
  impl_->last_execute_row_packet = decoded_execute ? result.row_packet : std::string();
  impl_->last_execute_server_diagnostics.clear();
  for (const auto& diagnostic : operation.diagnostics) {
    impl_->last_execute_server_diagnostics += diagnostic.code + "{";
    for (const auto& field : diagnostic.fields) impl_->last_execute_server_diagnostics += field.key + "=" + field.value + ";";
    impl_->last_execute_server_diagnostics += "}";
  }
#endif
  if (!decoded_execute) {
    if (!operation.diagnostics.empty()) {
      AddServerDiagnostics(operation.diagnostics, &result.messages);
    }
    if (result.messages.diagnostics.empty()) {
      AddDiagnostic(&result.messages,
                    "PARSER_SERVER_IPC.EXECUTE_RESULT_INVALID",
                    "the embedded canonical execute result payload is malformed");
    }
    result.accepted = false;
  }
#else
  (void)session;
  (void)statement_context;
  (void)submission;
  (void)data_packet;
  (void)cursor_requested;
  AddDiagnostic(&result.messages,
                "SBSQL.EMBEDDED.UNAVAILABLE",
                "embedded engine support is not linked into this SBsql parser build");
#endif
  return result;
}

ServerExecutionResult EmbeddedEngineClient::ExecuteSblr(
    const SessionContext& session,
    std::string_view encoded_sblr_envelope,
    bool cursor_requested) {
  return ExecuteSblrWithDataPacket(session, encoded_sblr_envelope, {}, cursor_requested);
}

ServerExecutionResult EmbeddedEngineClient::ExecuteSblrWithDataPacket(
    const SessionContext& session,
    std::string_view encoded_sblr_envelope,
    const std::vector<std::uint8_t>& data_packet,
    bool cursor_requested) {
  ServerExecutionResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  auto frame = BaseFrame(static_cast<std::uint16_t>(
                             scratchbird::server::sbps::MessageType::kExecuteSblr),
                         session);
  frame.header.payload_schema_id = kExecuteSblrV1PayloadSchema;
  frame.payload = scratchbird::server::EncodeExecuteSblrPayloadForTest(
      session.session_uuid.bytes,
      {},
      std::string(encoded_sblr_envelope),
      cursor_requested,
      data_packet);
  return DecodeExecutePayload(
      scratchbird::server::HandleExecuteSblr(&impl_->Registry(), impl_->State(), frame));
#else
  (void)session;
  (void)encoded_sblr_envelope;
  (void)data_packet;
  (void)cursor_requested;
  result.messages.diagnostics.push_back(MakeDiagnostic(
      "SBSQL.EMBEDDED.UNAVAILABLE",
      "ERROR",
      "embedded engine support is not linked into this SBsql parser build",
      "sbp_sbsql.embedded"));
  return result;
#endif
}

ServerFetchResult EmbeddedEngineClient::FetchCursor(const SessionContext& session,
                                                    const scratchbird::core::platform::Uuid& cursor_uuid,
                                                    const ipc::CursorStreamDescriptorV1& stream_descriptor,
                                                    std::uint64_t max_rows,
                                                    std::uint64_t max_bytes,
                                                    std::uint32_t fetch_flags) {
  ServerFetchResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  if (!stream_descriptor.complete() ||
      stream_descriptor.cursor_uuid != cursor_uuid || max_rows == 0 ||
      max_bytes == 0 || max_rows > stream_descriptor.max_chunk_rows ||
      max_bytes > stream_descriptor.max_chunk_bytes) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "SERVER.STREAM.DESCRIPTOR_INVALID", "ERROR",
        "embedded fetch requires the exact live cursor stream descriptor",
        "sbp_sbsql.embedded"));
    return result;
  }
  auto frame = BaseFrame(static_cast<std::uint16_t>(
                             scratchbird::server::sbps::MessageType::kFetch),
                         session);
  PutUuid(&frame.payload, session.session_uuid.bytes);
  PutUuid(&frame.payload, cursor_uuid.bytes);
  PutU64(&frame.payload, max_rows);
  PutU64(&frame.payload, max_bytes);
  PutU32(&frame.payload, fetch_flags);
  PutUuid(&frame.payload, stream_descriptor.stream_descriptor_uuid.bytes);
  PutU16(&frame.payload, stream_descriptor.descriptor_version);
  PutU64(&frame.payload, stream_descriptor.descriptor_generation);
  auto operation = scratchbird::server::HandleFetch(&impl_->Registry(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  if (operation.payload.size() < 16 + 8) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.FETCH_RESULT_INVALID",
        "ERROR",
        "The embedded fetch result payload is malformed.",
        "sbp_sbsql.embedded"));
    return result;
  }
  std::size_t offset = 0;
  result.cursor_uuid = scratchbird::core::platform::Uuid{GetUuid(operation.payload, offset)};
  offset += 16;
  result.row_count = GetU64(operation.payload, offset);
  offset += 8;
  if (!ReadString(operation.payload, &offset, &result.row_packet) ||
      offset >= operation.payload.size()) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.FETCH_RESULT_INVALID",
        "ERROR",
        "The embedded fetch result payload is malformed.",
        "sbp_sbsql.embedded"));
    return result;
  }
  result.end_of_cursor = operation.payload[offset++] != 0;
  if (!ReadString(operation.payload, &offset, &result.detail)) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.FETCH_RESULT_INVALID",
        "ERROR",
        "The embedded fetch result payload is malformed.",
        "sbp_sbsql.embedded"));
    return result;
  }
  result.accepted = true;
  return result;
#else
  (void)session;
  (void)cursor_uuid;
  (void)max_rows;
  (void)max_bytes;
  (void)fetch_flags;
  result.messages.diagnostics.push_back(MakeDiagnostic(
      "SBSQL.EMBEDDED.UNAVAILABLE",
      "ERROR",
      "embedded engine support is not linked into this SBsql parser build",
      "sbp_sbsql.embedded"));
  return result;
#endif
}

ServerCloseCursorResult EmbeddedEngineClient::CloseCursor(const SessionContext& session,
                                                          const scratchbird::core::platform::Uuid& cursor_uuid) {
  ServerCloseCursorResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  auto frame = BaseFrame(static_cast<std::uint16_t>(
                             scratchbird::server::sbps::MessageType::kCloseCursor),
                         session);
  frame.payload = scratchbird::server::EncodeCloseCursorPayloadForTest(
      session.session_uuid.bytes, cursor_uuid.bytes);
  auto operation = scratchbird::server::HandleCloseCursor(&impl_->Registry(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  std::size_t offset = 0;
  std::string outcome;
  if (!ReadString(operation.payload, &offset, &outcome) || offset + 16 > operation.payload.size()) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.CLOSE_CURSOR_RESULT_INVALID",
        "ERROR",
        "The embedded close-cursor result payload is malformed.",
        "sbp_sbsql.embedded"));
    return result;
  }
  result.accepted = outcome == "accepted";
  result.cursor_uuid = scratchbird::core::platform::Uuid{GetUuid(operation.payload, offset)};
  offset += 16;
  (void)ReadString(operation.payload, &offset, &result.detail);
  return result;
#else
  (void)session;
  (void)cursor_uuid;
  result.messages.diagnostics.push_back(MakeDiagnostic(
      "SBSQL.EMBEDDED.UNAVAILABLE",
      "ERROR",
      "embedded engine support is not linked into this SBsql parser build",
      "sbp_sbsql.embedded"));
  return result;
#endif
}

ServerCloseCursorResult EmbeddedEngineClient::CancelCursor(const SessionContext& session,
                                                           const scratchbird::core::platform::Uuid& cursor_uuid) {
  ServerCloseCursorResult result;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  auto frame = BaseFrame(static_cast<std::uint16_t>(
                             scratchbird::server::sbps::MessageType::kCloseCursor),
                         session);
  frame.payload = scratchbird::server::EncodeCancelCursorPayloadForTest(
      session.session_uuid.bytes, cursor_uuid.bytes);
  auto operation = scratchbird::server::HandleCloseCursor(&impl_->Registry(), frame);
  if (!operation.accepted) {
    AddServerDiagnostics(operation.diagnostics, &result.messages);
    return result;
  }
  std::size_t offset = 0;
  std::string outcome;
  if (!ReadString(operation.payload, &offset, &outcome) || offset + 16 > operation.payload.size()) {
    result.messages.diagnostics.push_back(MakeDiagnostic(
        "PARSER_SERVER_IPC.CLOSE_CURSOR_RESULT_INVALID",
        "ERROR",
        "The embedded cancel-cursor result payload is malformed.",
        "sbp_sbsql.embedded"));
    return result;
  }
  result.accepted = outcome == "accepted";
  result.cursor_uuid = scratchbird::core::platform::Uuid{GetUuid(operation.payload, offset)};
  offset += 16;
  (void)ReadString(operation.payload, &offset, &result.detail);
  return result;
#else
  (void)session;
  (void)cursor_uuid;
  result.messages.diagnostics.push_back(MakeDiagnostic(
      "SBSQL.EMBEDDED.UNAVAILABLE",
      "ERROR",
      "embedded engine support is not linked into this SBsql parser build",
      "sbp_sbsql.embedded"));
  return result;
#endif
}

ServerManagementResult EmbeddedEngineClient::Manage(const SessionContext& session,
                                                    std::string_view operation_key,
                                                    std::string_view target_uuid,
                                                    std::string_view mode,
                                                    std::string_view audit_reason,
                                                    std::uint64_t timeout_ms,
                                                    bool include_history) {
  (void)session;
  (void)target_uuid;
  (void)mode;
  (void)audit_reason;
  (void)timeout_ms;
  (void)include_history;
  ServerManagementResult result;
  result.operation_key = std::string(operation_key);
  result.messages.diagnostics.push_back(MakeDiagnostic(
      "SBSQL.EMBEDDED.SERVER_MANAGEMENT_UNAVAILABLE",
      "ERROR",
      "server lifecycle management is not available in embedded single-database mode",
      "sbp_sbsql.embedded"));
  return result;
}

bool EmbeddedEngineClient::DisconnectSession(const SessionContext& session,
                                             MessageVectorSet* messages) {
  if (!session.authenticated) return true;
#if defined(SCRATCHBIRD_SBSQL_ENABLE_EMBEDDED_ENGINE_DIRECT)
  auto frame = BaseFrame(static_cast<std::uint16_t>(
                             scratchbird::server::sbps::MessageType::kDisconnectNotice),
                         session);
  const auto exact_system_uuid = [](const scratchbird::core::platform::Uuid& identity, const auto& bytes) {
    return !identity.is_nil() && identity.bytes == bytes &&
           (bytes[6] & 0xf0) == 0x70 && (bytes[8] & 0xc0) == 0x80;
  };
  if (!exact_system_uuid(session.session_uuid, frame.header.session_uuid)) {
    AddDiagnostic(messages, "PARSER_SERVER_IPC.SESSION_MISMATCH",
                  "Embedded disconnect requires the bound UUIDv7 session identity.");
    return false;
  }
  if (!exact_system_uuid(session.connection_uuid, frame.header.connection_uuid)) {
    AddDiagnostic(messages, "PARSER_SERVER_IPC.CONNECTION_MISMATCH",
                  "Embedded disconnect requires the bound UUIDv7 connection identity.");
    return false;
  }
  // Use the same current private handler request as the routed client. This
  // bridge must migrate with both endpoints to canonical schema 1074.
  PutUuid(&frame.payload, frame.header.session_uuid);
  PutString(&frame.payload, "parser_disconnect_notice");
  auto operation = scratchbird::server::HandleDisconnectNotice(&impl_->Registry(), frame);
  AddServerDiagnostics(operation.diagnostics, messages);
  if (!operation.accepted) {
    return false;
  }
  // In-process results have no transport connection header; the handler has
  // already checked the exact request connection against its session registry.
  const auto disposition = ipc::ValidatePrivateDisconnectResult(
      operation.response_message_type, operation.response_schema_id,
      operation.frame_flags, frame.header.connection_uuid,
      operation.session_uuid, frame.header.connection_uuid,
      frame.header.session_uuid, operation.payload);
  if (disposition == ipc::DisconnectResultDisposition::detached) return true;
  if (disposition == ipc::DisconnectResultDisposition::recovery_quarantined) {
    if (messages != nullptr &&
        std::none_of(operation.diagnostics.begin(), operation.diagnostics.end(),
                     [](const auto& diagnostic) {
                       return diagnostic.code ==
                              "PARSER_SERVER_IPC.DISCONNECT_OUTCOME_UNKNOWN";
                     })) {
      messages->diagnostics.push_back(MakeDiagnostic(
          "PARSER_SERVER_IPC.DISCONNECT_OUTCOME_UNKNOWN", "WARNING",
          "The engine retained session recovery state; embedded cleanup is not complete.",
          "sbp_sbsql.embedded"));
    }
  } else {
    AddDiagnostic(messages, "PARSER_SERVER_IPC.FRAME_PAYLOAD_INVALID",
                  "The embedded handler did not return an exact terminal cleanup result.");
  }
  return false;
#else
  AddDiagnostic(messages, "PARSER_SERVER_IPC.SESSION_NOT_BOUND",
                "This parser build has no embedded engine route to clean up an authenticated session.");
  return false;
#endif
}

}  // namespace scratchbird::parser::sbsql
