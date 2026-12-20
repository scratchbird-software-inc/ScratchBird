// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "parser_client_types.hpp"
#include "public_relation_type_shape_codec.hpp"
#include "parser_ipc_common.hpp"
#include "sbps_bulk_import_stream_codec.hpp"
#include "create_database_detached_codec.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace scratchbird::parser::ipc {

// Appends one non-authoritative diagnostics record through the transport
// observability boundary. Parser workers may report trace material here, but
// never open or own filesystem paths themselves.
void AppendNonAuthoritativeDiagnosticTraceLine(
    const char* environment_variable,
    std::string_view line);

struct SbpsClientChannelState;

struct CursorStreamDescriptorV1 {
  bool present{false};
  scratchbird::core::platform::Uuid stream_descriptor_uuid;
  std::uint16_t descriptor_version{0};
  std::uint64_t descriptor_generation{0};
  scratchbird::core::platform::Uuid cursor_uuid;
  scratchbird::core::platform::Uuid execution_uuid;
  scratchbird::core::platform::Uuid result_set_uuid;
  scratchbird::core::platform::Uuid row_descriptor_uuid;
  scratchbird::core::platform::Uuid snapshot_uuid;
  std::uint64_t max_chunk_rows{0};
  std::uint64_t max_chunk_bytes{0};

  [[nodiscard]] bool complete() const {
    return present && !stream_descriptor_uuid.is_nil() &&
           descriptor_version == 1 && descriptor_generation != 0 &&
           !cursor_uuid.is_nil() && !execution_uuid.is_nil() &&
           !result_set_uuid.is_nil() && !row_descriptor_uuid.is_nil() &&
           !snapshot_uuid.is_nil() && max_chunk_rows != 0 &&
           max_chunk_bytes != 0;
  }
};

struct ServerExecutionResult {
  bool accepted{false};
  std::string operation_id;
  scratchbird::core::platform::Uuid cursor_uuid;
  std::uint64_t row_count{0};
  std::uint64_t affected_rows{0};
  bool affected_rows_present{false};
  std::string row_packet;
  CursorStreamDescriptorV1 cursor_stream_descriptor;
  bool transaction_state_present{false};
  std::uint64_t local_transaction_id{0};
  std::uint64_t snapshot_visible_through_local_transaction_id{0};
  scratchbird::core::platform::Uuid transaction_uuid;
  std::string transaction_timestamp;
  // SBPS V2 transaction outcome.  These fields are explicit so a compatibility
  // bridge never infers finality or a retaining replacement from free-form
  // result text and never retries an already-applied commit/rollback.
  bool selected_transaction_present{false};
  ParserTransactionSelector selected_transaction;
  ParserTransactionFinality finality_state{
      ParserTransactionFinality::kNotApplicable};
  bool finality_applied{false};
  bool catalog_invalidation_applied{false};
  bool finalized_transaction_present{false};
  ParserTransactionSelector finalized_transaction;
  bool replacement_transaction_present{false};
  ParserTransactionSelector replacement_transaction;
  ParserTransactionReplacementReason replacement_reason{
      ParserTransactionReplacementReason::kNone};
  std::string transaction_outcome_detail;
  std::string transaction_diagnostic_code;
  MessageVectorSet messages;
};

struct ServerPrepareSblrResult {
  bool accepted{false};
  // Prepare is non-replayable after its V2 request reaches the transport.  A
  // missing/malformed response can therefore leave an engine-owned prepared
  // object whose existence cannot be inferred by the parser.  These typed
  // fields require the caller to quarantine its physical route instead of
  // retrying or guessing from diagnostics.
  bool outcome_unknown{false};
  bool caller_cleanup_required{false};
  scratchbird::core::platform::Uuid prepared_statement_uuid;
  std::string operation_id;
  std::string detail;
  MessageVectorSet messages;
};

struct ServerFetchResult {
  bool accepted{false};
  scratchbird::core::platform::Uuid cursor_uuid;
  std::uint64_t row_count{0};
  std::string row_packet;
  std::string detail;
  bool end_of_cursor{false};
  MessageVectorSet messages;
};

struct ServerCloseCursorResult {
  bool accepted{false};
  // A close is bound to the negotiated physical session route.  Transport
  // loss after write makes the close outcome unknowable; loss before write
  // still makes the route unusable and requires caller-owned cleanup.
  bool outcome_unknown{false};
  bool caller_cleanup_required{false};
  bool route_fatal{false};
  scratchbird::core::platform::Uuid cursor_uuid;
  std::string detail;
  MessageVectorSet messages;
};

struct ServerClosePreparedSblrResult {
  bool accepted{false};
  bool outcome_unknown{false};
  bool caller_cleanup_required{false};
  bool route_fatal{false};
  scratchbird::core::platform::Uuid prepared_statement_uuid;
  std::string detail;
  MessageVectorSet messages;
};

struct ServerStatementContextResult {
  bool accepted{false};
  ParserStatementContext context;
  MessageVectorSet messages;
};

struct ServerLiteralBindingResult {
  bool accepted{false};
  std::vector<std::uint8_t> canonical_payload;
  MessageVectorSet messages;
};

struct ServerParameterBindingResult {
  bool accepted{false};
  std::vector<std::uint8_t> canonical_payload;
  MessageVectorSet messages;
};

struct ServerVariableBindingResult {
  bool accepted{false};
  // Coordination may durably allocate an engine-owned descriptor before the
  // response is lost or found malformed.  Callers must then retry the exact
  // canonical request instead of minting a replacement receipt/occurrence.
  bool outcome_unknown{false};
  std::vector<std::uint8_t> canonical_payload;
  MessageVectorSet messages;
};

struct ServerBulkImportBindResult {
  bool accepted{false};
  bool outcome_unknown{false};
  scratchbird::wire::sbps_bulk_import::BindAck binding;
  MessageVectorSet messages;
};
struct ServerBulkImportChunkResult {
  bool accepted{false};
  // The request may have reached durable append even though no exact ACK was
  // received.  Callers may only retry the byte-identical chunk identity.
  bool outcome_unknown{false};
  scratchbird::wire::sbps_bulk_import::ChunkAck acknowledgement;
  MessageVectorSet messages;
};
struct ServerBulkImportSealResult {
  bool accepted{false};
  // The request may have durably sealed the stream.  Recovery must replay the
  // same seal tuple; it must never mint a replacement stream or descriptor.
  bool outcome_unknown{false};
  scratchbird::wire::sbps_bulk_import::SealAck acknowledgement;
  MessageVectorSet messages;
};

struct VariableFrameCoordination {
  scratchbird::core::platform::Uuid public_coordination_uuid;
  scratchbird::core::platform::Uuid operation_uuid;
  std::uint64_t coordinator_generation{0};
  std::uint64_t frame_generation{0};

  [[nodiscard]] bool present() const {
    return !public_coordination_uuid.is_nil() && !operation_uuid.is_nil() &&
           coordinator_generation != 0 && frame_generation != 0;
  }
};

enum class ParameterExecutionMode : std::uint8_t {
  kDirect = 0,
  kPrepared = 1,
  kBatch = 2,
  kDynamic = 3,
};

struct ParameterExecutionCoordination {
  ParameterExecutionMode mode{ParameterExecutionMode::kDirect};
  scratchbird::core::platform::Uuid public_coordination_uuid;
  scratchbird::core::platform::Uuid operation_uuid;
  std::uint64_t coordinator_generation{0};

  [[nodiscard]] bool present() const {
    return !public_coordination_uuid.is_nil() && !operation_uuid.is_nil() &&
           coordinator_generation != 0;
  }
};

struct ServerParameterCoordinationResult {
  bool accepted{false};
  ParameterExecutionCoordination coordination;
  MessageVectorSet messages;
};

struct PreparedParameterSlotReference {
  std::uint32_t slot_ordinal{0};
  std::array<std::uint8_t, 16> slot_uuid{};
  std::array<std::uint8_t, 16> datatype_descriptor_uuid{};
  std::array<std::uint8_t, 16> datatype_type_uuid{};
  std::uint64_t datatype_descriptor_generation{0};
  std::uint8_t direction{0};
  std::uint8_t nullable{0};
};

struct PreparedParameterReference {
  scratchbird::core::platform::Uuid prepared_statement_uuid;
  std::uint64_t prepared_generation{0};
  scratchbird::core::platform::Uuid operation_uuid;
  std::uint64_t coordination_generation{0};
  // Retained only from the authenticated SBPG/SBPA preparation exchange.
  // These values are not encoded into the public 56-byte prepared reference;
  // they let a later SBsql BIND copy the exact engine-issued slot authority
  // without inferring identities from SQL text or host values.
  std::array<std::uint8_t, 16> parameter_set_uuid{};
  std::uint64_t parameter_set_generation{0};
  std::array<std::uint8_t, 32> ordered_slot_table_sha256{};
  std::array<std::uint8_t, 16> batch_uuid{};
  std::uint64_t batch_generation{0};
  std::array<std::uint8_t, 16> dynamic_package_uuid{};
  std::uint64_t dynamic_generation{0};
  std::vector<PreparedParameterSlotReference> slots;
  // Exact engine-issued SBPA retained for the subsequent private PREPARE
  // bind.  This is admission evidence, not a client-authored type demand;
  // the engine re-decodes it and compares every field with receipt-private
  // parameter authority before publishing the named statement.
  std::vector<std::uint8_t> canonical_parameter_admission;

  [[nodiscard]] bool present() const {
    const auto nonzero = [](const auto& value) {
      return std::any_of(value.begin(), value.end(),
                         [](std::uint8_t byte) { return byte != 0; });
    };
    return !prepared_statement_uuid.is_nil() && prepared_generation != 0 &&
           !operation_uuid.is_nil() && coordination_generation != 0 &&
           nonzero(parameter_set_uuid) && parameter_set_generation != 0 &&
           nonzero(ordered_slot_table_sha256) && !slots.empty() &&
           !canonical_parameter_admission.empty();
  }
};

struct ServerPreparedParameterFinalizeResult {
  bool accepted{false};
  PreparedParameterReference prepared;
  MessageVectorSet messages;
};

// Deterministic protocol-conformance hook.  Production callers receive the
// same validation through the routed execute APIs.
bool DecodeExecuteResultPayloadV2ForTest(
    const std::vector<std::uint8_t>& payload,
    ServerExecutionResult* result,
    MessageVectorSet* messages);
bool DecodePrepareResultPayloadV2ForTest(
    const std::vector<std::uint8_t>& payload,
    ServerPrepareSblrResult* result,
    MessageVectorSet* messages);

// Canonical value-free schema-4015 request bytes used only as the SBPT
// template suffix. Runtime parameter values remain exclusively in a fresh
// schema-4017 EXECUTE request.
std::vector<std::uint8_t> EncodePreparedParameterSchema4015Template(
    const ParserSessionContext& session,
    const ParserStatementContext& statement_context,
    const ParserCanonicalSblrSubmission& submission);
// Shared production decoder for embedded and socket diagnostic frames.
// Callers retain request-correlation validation before interpreting payloads.
bool DecodeDiagnosticFrame(
    const std::vector<std::uint8_t>& encoded_frame,
    MessageVectorSet* messages);
bool DecodeDiagnosticFrameForTest(
    const std::vector<std::uint8_t>& encoded_frame,
    MessageVectorSet* messages);
bool DecodeAcquireStatementContextResultPayloadV1ForTest(
    const std::vector<std::uint8_t>& payload,
    ParserStatementContext* context,
    bool session_memory_simulated = false);  // SU-1 round 4: number 0 only for a memory_simulated session
bool DecodeAcquireStatementContextResultPayloadV4ForTest(
    const std::vector<std::uint8_t>& payload,
    ParserStatementContext* context);
bool DecodeAcquireStatementContextResultPayloadV5ForTest(
    const std::vector<std::uint8_t>& payload,
    ParserStatementContext* context);
bool DecodeAcquireStatementContextResultPayloadV6ForTest(
    const std::vector<std::uint8_t>& payload,
    ParserStatementContext* context);
bool DecodeAcquireStatementContextResultPayloadV7ForTest(
    const std::vector<std::uint8_t>& payload,
    ParserStatementContext* context);
bool DecodeAcquireStatementContextResultPayloadV8ForTest(
    const std::vector<std::uint8_t>& payload,
    ParserStatementContext* context);
bool DecodeAcquireStatementContextResultPayloadV9ForTest(
    const std::vector<std::uint8_t>& payload,
    ParserStatementContext* context);
bool DecodeAcquireStatementContextResultPayloadV10ForTest(
    const std::vector<std::uint8_t>& payload,
    ParserStatementContext* context);
bool DecodeAcquireStatementContextResultPayloadV11ForTest(
    const std::vector<std::uint8_t>& payload,
    ParserStatementContext* context);
// S4h part 1: the AUTH result tail (after the fixed fields) as AuthenticateAndAttach reads it; offset is where the detail string starts.
bool ParseAuthResultTailForTest(const std::vector<std::uint8_t>& payload, std::size_t offset, bool* present,
                                std::uint64_t* order, std::array<std::uint8_t, 16>* uuid, bool* simulated = nullptr);
// Production-neutral codecs shared by socket SBPS and the authenticated
// in-process embedded route.  Both routes use the same exact V11 statement
// receipt and canonical execute request/result bytes.
std::vector<std::uint8_t> EncodeNativeStatementContextRequestPayloadV11(
    const ParserSessionContext& session,
    const ParserTransactionSelector& transaction);
bool DecodeNativeStatementContextResultPayloadV11(
    const std::vector<std::uint8_t>& payload,
    ParserStatementContext* context);
std::vector<std::uint8_t> EncodeCanonicalExecuteRequestPayload(
    const ParserSessionContext& session,
    const ParserStatementContext& statement_context,
    const ParserCanonicalSblrSubmission& submission,
    const std::vector<std::uint8_t>& data_packet,
    bool cursor_requested,
    std::uint32_t* request_schema_id);
// typed_uuid_negotiated: true only for a session whose receipt was the NATIVE variant (wire extension 76); see SB_SBMV_TYPED_UUID_FIELDS in the .cpp.
bool DecodeCanonicalExecuteResultPayload(
    const std::vector<std::uint8_t>& payload,
    const std::array<std::uint8_t, 16>& request_uuid,
    ServerExecutionResult* result,
    MessageVectorSet* messages,
    bool typed_uuid_negotiated = false,
    bool session_memory_simulated = false);  // SU-1 round 4: number 0 only for a memory_simulated session
// Deterministic seam: decodes one SBMV set (the V2 typed diagnostic trailer) and appends its diagnostics; `refusal_reason` names a typed-field refusal.
bool DecodeTypedMessageVectorForTest(
    const std::vector<std::uint8_t>& payload,
    const std::array<std::uint8_t, 16>& request_uuid,
    bool typed_uuid_negotiated,
    std::string* refusal_reason,
    MessageVectorSet* messages);
std::vector<std::uint8_t>
EncodeAcquireStatementContextRequestPayloadV1ForTest(
    const ParserSessionContext& session,
    const ParserTransactionSelector& transaction);
std::vector<std::uint8_t> EncodeCanonicalExecutePayloadV1ForTest(
    const ParserSessionContext& session,
    const ParserStatementContext& statement_context,
    const ParserCanonicalSblrSubmission& submission,
    const std::vector<std::uint8_t>& data_packet,
    bool cursor_requested);
bool V2RequestMayRetryAfterWriteForTest(std::uint32_t schema_id);
bool SessionBoundRequestMayRetryAfterWriteForTest(std::uint32_t schema_id);

struct ServerManagementResult {
  bool accepted{false};
  std::string operation_key;
  std::string payload;
  MessageVectorSet messages;
};

struct AuthCredentialEnvelope {
  std::string provider_family{"local_password"};
  std::string principal;
  std::string requested_database{"default"};
  std::string requested_language{"en"};
  std::string requested_role;
  std::string application_name;
  std::string credential_evidence;
  bool credential_evidence_present{false};
  bool credential_invalid{false};
  bool mfa_required{false};
  bool mfa_evidence_present{false};
};

// Neutral, engine-owned projection of one persisted MGA relation column.
// Compatibility families may render this canonical metadata, but no upstream
// type ids, catalog ids, grammar policy, or presentation policy crosses SBPS.
struct PublicRelationColumnDescriptor {
  scratchbird::core::platform::Uuid column_uuid;
  std::uint32_t ordinal{0};
  std::string canonical_name_key;
  scratchbird::core::platform::Uuid type_descriptor_uuid;
  std::string type_descriptor_kind;
  std::string canonical_type_name;
  std::string encoded_type_descriptor; // Non-identity scalar attributes only.
  PublicRelationTypeShapeV1 type_shape;
  scratchbird::core::platform::Uuid datatype_descriptor_uuid;
  bool nullable{true};
  bool generated{false};
  bool identity_column{false};
  scratchbird::core::platform::Uuid charset_uuid;
  std::string charset_canonical_name;
  scratchbird::core::platform::Uuid collation_uuid;
  std::string collation_canonical_name;
  std::uint32_t character_length{0};
  std::uint32_t charset_min_bytes{0};
  std::uint32_t charset_max_bytes{0};
  bool charset_variable_width{false};
  bool datatype_identity_present{false};
  std::uint64_t datatype_descriptor_generation{0};
  scratchbird::core::platform::Uuid datatype_type_uuid;
  std::uint64_t datatype_type_generation{0};
  std::string datatype_codec_id;
  std::uint16_t datatype_codec_version{0};
  std::uint64_t datatype_codec_generation{0};
  std::uint32_t datatype_canonical_value_bytes{0};
  std::uint8_t datatype_null_encoding{0};
};

struct PublicRelationDescriptor {
  bool present{false};
  scratchbird::core::platform::Uuid descriptor_uuid;
  scratchbird::core::platform::Uuid relation_uuid;
  scratchbird::core::platform::Uuid schema_uuid;
  std::uint64_t descriptor_generation{0};
  // Exact current resource catalog epoch under which every projected
  // resource UUID was revalidated.  This is not represented as a claim that
  // the MGA relation-storage descriptor persisted this scalar epoch.
  std::uint64_t validated_resource_epoch{0};
  scratchbird::core::platform::Uuid datatype_catalog_snapshot_uuid;
  std::uint64_t datatype_catalog_generation{0};
  std::uint64_t datatype_registry_generation{0};
  std::vector<PublicRelationColumnDescriptor> columns;
};

struct PublicNameResolutionResult {
  struct ResourceDescriptor {
    bool present{false};
    std::string resource_family;
    std::string canonical_name;
    scratchbird::core::platform::Uuid parent_resource_uuid;
    std::string parent_canonical_name;
    scratchbird::core::platform::Uuid default_collation_uuid;
    std::string default_collation_name;
    std::uint64_t resource_epoch{0};
    std::uint64_t family_epoch{0};
    std::string family_version;
    std::uint32_t min_bytes{0};
    std::uint32_t max_bytes{0};
    bool variable_width{false};
    bool default_for_parent{false};
    bool case_insensitive{false};
    bool accent_insensitive{false};
  };

  bool resolved{false};
  scratchbird::core::platform::Uuid object_uuid;
  std::string canonical_name;
  std::string object_class;
  // Neutral engine-owned semantic detail returned by public name resolution.
  // Parser families may consume recognized descriptors but cannot persist or
  // reinterpret this text as transaction, storage, or authorization state.
  std::string resolution_detail;
  std::uint64_t catalog_epoch{0};
  std::uint64_t security_epoch{0};
  ResourceDescriptor resource_descriptor;
  PublicRelationDescriptor relation_descriptor;
  MessageVectorSet messages;
};

// One exact V3 relation-projection demand. Batch callers retain the request
// order and every member is still carried by its own correlated SBPS V3
// request; this structure does not introduce a name-only authority cache.
struct PublicRelationResolutionRequest {
  std::string presented_name;
  bool quoted{false};
  std::string object_class{"relation"};
};

// Production V3 relation-projection codecs shared by the socket-backed and
// embedded authenticated parser routes.  Both routes must emit and consume
// byte-identical transaction-bound requests/results.
std::vector<std::uint8_t> EncodeResolveNameRequestPayloadV3(
    const ParserSessionContext& session,
    std::string_view presented_name,
    bool quoted,
    std::string_view object_class,
    const ParserClientConfig& config,
    const ParserTransactionSelector& transaction,
    std::uint8_t projection_flags);
bool DecodeResolveNameResultPayloadV3(
    const std::vector<std::uint8_t>& payload,
    bool require_relation_descriptor,
    PublicNameResolutionResult* result);

// Deterministic neutral protocol-conformance hooks.  They exercise the same
// production request/result codecs without exposing any parser-family policy.
std::vector<std::uint8_t> EncodeResolveNameRequestPayloadV2ForTest(
    const ParserSessionContext& session,
    std::string_view presented_name,
    bool quoted,
    std::string_view object_class,
    const ParserClientConfig& config,
    const ParserTransactionSelector& transaction);
std::vector<std::uint8_t> EncodeResolveNameRequestPayloadV3ForTest(
    const ParserSessionContext& session,
    std::string_view presented_name,
    bool quoted,
    std::string_view object_class,
    const ParserClientConfig& config,
    const ParserTransactionSelector& transaction,
    std::uint8_t projection_flags);
bool DecodeResolveNameResultPayloadV3ForTest(
    const std::vector<std::uint8_t>& payload,
    bool require_relation_descriptor,
    PublicNameResolutionResult* result);
bool ValidatePublicRelationDatatypeIdentityV3ForTest(
    const PublicRelationDescriptor& descriptor,
    const PublicRelationColumnDescriptor& column);

// SB_CREATE_DETACHED_SBPS_WIRE (owner 2026-12-20): the decoded answers of the two detached-create requests.
struct CreateDetachedPlanResult {
  bool ok = false;
  std::vector<create_detached::PlannedName> names;
  MessageVectorSet messages;
};
struct CreateDetachedCreateResult {
  bool ok = false;
  bool sent = false;  // the request reached the server (a refusal after this is the server's or the engine's)
  create_detached::CreateResult result;
  MessageVectorSet messages;
};

class SbpsClient {
 public:
  explicit SbpsClient(std::string endpoint);
  ~SbpsClient();

  SbpsClient(const SbpsClient&) = delete;
  SbpsClient& operator=(const SbpsClient&) = delete;
  SbpsClient(SbpsClient&& other) noexcept;
  SbpsClient& operator=(SbpsClient&& other) noexcept;

  [[nodiscard]] bool configured() const { return !endpoint_.empty(); }

  bool SendHello(MessageVectorSet* messages) const;
  bool AuthenticateAndAttach(const AuthCredentialEnvelope& credentials,
                             const ParserClientConfig& config,
                             ParserSessionContext* session,
                             MessageVectorSet* messages) const;
  bool AuthenticateAndAttach(std::string_view auth_payload,
                             const ParserClientConfig& config,
                             ParserSessionContext* session,
                             MessageVectorSet* messages) const;
  PublicNameResolutionResult ResolveNamePublic(const ParserSessionContext& session,
                                               std::string_view presented_name,
                                               bool quoted,
                                               std::string_view object_class,
                                               const ParserClientConfig& config) const;
  PublicNameResolutionResult ResolveNamePublicUncached(const ParserSessionContext& session,
                                                       std::string_view presented_name,
                                                       bool quoted,
                                                       std::string_view object_class,
                                                       const ParserClientConfig& config) const;
  PublicNameResolutionResult ResolveNamePublicOnTransaction(
      const ParserSessionContext& session,
      std::string_view presented_name,
      bool quoted,
      std::string_view object_class,
      const ParserClientConfig& config,
      const ParserTransactionSelector& transaction) const;
  // Negotiated V3 exact-transaction name resolution without requesting a
  // relation extension. The base result may carry bounded engine-owned
  // semantic detail for object classes such as persisted views.
  PublicNameResolutionResult ResolveNameSemanticPublicOnTransaction(
      const ParserSessionContext& session,
      std::string_view presented_name,
      bool quoted,
      std::string_view object_class,
      const ParserClientConfig& config,
      const ParserTransactionSelector& transaction) const;
  PublicNameResolutionResult ResolveRelationDescriptorPublicOnTransaction(
      const ParserSessionContext& session,
      std::string_view presented_name,
      bool quoted,
      std::string_view object_class,
      const ParserClientConfig& config,
      const ParserTransactionSelector& transaction) const;
  std::vector<PublicNameResolutionResult>
  ResolveRelationDescriptorsPublicOnTransaction(
      const ParserSessionContext& session,
      const std::vector<PublicRelationResolutionRequest>& requests,
      const ParserClientConfig& config,
      const ParserTransactionSelector& transaction) const;
  PublicNameResolutionResult RenderUuidPublic(const ParserSessionContext& session,
                                              const scratchbird::core::platform::Uuid& object_uuid) const;
  // SEARCH_KEY: SB_CREATE_DETACHED_SBPS_WIRE (owner 2026-12-20). Transport only: send the create request to the connected server
  // as the plan-names request (746) or the detached create (748) and decode its answer. The parser's own rule over the planned
  // names (CheckPlannedCreateNames) is the CALLER's step between the two (the SBsql worker's RunPlannedCreate); this client
  // decides nothing. The server writes and closes the new file and never opens it.
  CreateDetachedPlanResult PlanCreateNamesDetached(const ParserSessionContext& session,
                                                   const create_detached::Request& request) const;
  CreateDetachedCreateResult CreateDatabaseDetached(const ParserSessionContext& session,
                                                    const create_detached::Request& request) const;
  ServerStatementContextResult AcquireStatementContext(
      const ParserSessionContext& session,
      const ParserTransactionSelector& transaction) const;
  ServerStatementContextResult AcquireNativeStatementContext(
      const ParserSessionContext& session,
      const ParserTransactionSelector& transaction) const;
  ServerParameterCoordinationResult BeginParameterExecutionCoordination(
      const ParserSessionContext& session,
      ParameterExecutionMode mode,
      const scratchbird::core::platform::Uuid& operation_uuid,
      const scratchbird::core::platform::Uuid& public_prepared_uuid = {},
      const scratchbird::core::platform::Uuid& public_dynamic_package_uuid = {}) const;
  ServerStatementContextResult AcquireParameterStatementContext(
      const ParserSessionContext& session,
      const ParserTransactionSelector& transaction,
      const ParameterExecutionCoordination& coordination) const;
  ServerLiteralBindingResult NegotiateLiteralDescriptors(
      const ParserSessionContext& session,
      const std::vector<std::uint8_t>& canonical_sbln) const;
  ServerLiteralBindingResult IssueContextualTextLiteralProfiles(
      const ParserSessionContext& session,
      const std::vector<std::uint8_t>& canonical_sbtlnr) const;
  ServerLiteralBindingResult FinalizeLiteralBinding(
      const ParserSessionContext& session,
      const std::vector<std::uint8_t>& canonical_sblf) const;
  ServerParameterBindingResult NegotiateParameterDescriptors(
      const ParserSessionContext& session,
      const std::vector<std::uint8_t>& canonical_sbpr) const;
  ServerParameterBindingResult FinalizeParameterBinding(
      const ParserSessionContext& session,
      const std::vector<std::uint8_t>& canonical_sbpf) const;
  ServerVariableBindingResult BeginVariableFrame(
      const ParserSessionContext& session,
      const std::vector<std::uint8_t>& canonical_sbvb) const;
  ServerStatementContextResult AcquireVariableStatementContext(
      const ParserSessionContext& session,
      const ParserTransactionSelector& transaction,
      const VariableFrameCoordination& coordination) const;
  ServerVariableBindingResult NegotiateVariableDescriptors(
      const ParserSessionContext& session,
      const std::vector<std::uint8_t>& canonical_sbvr) const;
  ServerVariableBindingResult AssignVariableValues(
      const ParserSessionContext& session,
      const std::vector<std::uint8_t>& canonical_sbvy) const;
  ServerVariableBindingResult FinalizeVariableBinding(
      const ParserSessionContext& session,
      const std::vector<std::uint8_t>& canonical_sbvf) const;
  ServerVariableBindingResult CloseVariableFrame(
      const ParserSessionContext& session,
      const std::vector<std::uint8_t>& canonical_sbvx) const;
  ServerVariableBindingResult IssueSourceMapDescriptor(
      const ParserSessionContext& session,
      const std::vector<std::uint8_t>& canonical_smrq) const;
  ServerVariableBindingResult IssueErrorVectorDescriptor(
      const ParserSessionContext& session,
      const std::vector<std::uint8_t>& canonical_evrq) const;
  ServerVariableBindingResult CoordinateSavepoint(
      const ParserSessionContext& session,
      const std::vector<std::uint8_t>& canonical_spcr) const;
  ServerVariableBindingResult CoordinateAutonomousFrame(
      const ParserSessionContext& session,
      const std::vector<std::uint8_t>& canonical_afcr) const;
  ServerVariableBindingResult CoordinateReservationRelease(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateTemporaryInstanceCleanup(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateCursorOpen(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateReadByKey(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateReadRange(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateReadStream(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateResultSetPass(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAccessCursorOpen(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAccessCursorFetch(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAccessCursorClose(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateInsert(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateUpdate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDmlDeleteRowsBind(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDmlUpdateRowsBind(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDmlPlanImportRowsBind(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult BindStmtPrepare(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateStmtPrepare(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult BindStmtExecuteDirect(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateStmtExecuteDirect(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateStmtExecute(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult BindStmtFree(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateStmtFree(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult BindStmtCancel(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateStmtCancel(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult BindParameterBind(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateParameterBind(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateResultPage(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult BindQueryExplain(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateQueryExplain(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult BindNameResolve(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateNameResolve(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult BindParseText(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateParseText(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult BindCatalogEpochCheck(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateCatalogEpochCheck(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult BindDatabaseAttach(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult RetainSourceArtifact(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDatabaseAttach(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateOptimizerStatsRead(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateOptimizerStatsDrop(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDelete(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateMerge(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateTableTruncate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateTableAnalyze(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateBulkImportStream(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerBulkImportBindResult BindBulkImportStream(const ParserSessionContext&, const scratchbird::wire::sbps_bulk_import::Bind&) const;
  ServerBulkImportChunkResult AppendBulkImportStream(const ParserSessionContext&, const scratchbird::wire::sbps_bulk_import::Chunk&) const;
  ServerBulkImportSealResult SealBulkImportStream(const ParserSessionContext&, const scratchbird::wire::sbps_bulk_import::Seal&) const;
  ServerVariableBindingResult CoordinateBulkExportStream(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateStatementBatch(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAtomicCas(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAtomicRmw(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAdvisoryLock(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAdvisoryLockRelease(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateFunctionCall(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateOperatorCall(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateCast(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateCompare(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDomainOperation(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateUdrInvoke(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateProcedureInvoke(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateFunctionInvoke(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAggregateInvoke(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSequenceNextval(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSequenceCurrval(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSequenceSetval(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateQueryNumeric(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAdvancedDatatypeFamily(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateProject(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateCatalogIntrospect(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateKvStructuredRead(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateKvStructuredMutate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateKvStructuredScan(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateKvStructuredStreamRead(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateKvStructuredStreamAppend(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateKvStructuredTimeseries(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSystemConfigSet(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateDomain(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterDomain(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateView(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreatePublication(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterPublication(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropPublication(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateSubscription(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterSubscription(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropSubscription(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateOperator(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropOperator(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateOperatorClass(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropOperatorClass(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateOperatorFamily(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterOperatorFamily(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropOperatorFamily(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateExtension(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterExtension(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropExtension(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateClusterCreatePlacementPolicy(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateClusterAlterPlacementPolicy(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateClusterDropPlacementPolicy(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateVersionedBranchCreate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateVersionedBranchDelete(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateVersionedDiff(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateVersionedTag(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateVersionedRevert(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateVersionedReset(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateBitemporalAsOf(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateVerifiableHistoryProve(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateVerifyProofDescriptor(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateVersionedMerge(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateVersionedHashRead(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateVersionedStatusRead(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAccelLlvmPolicySet(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAccelLlvmCompile(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAccelLlvmInspect(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAccelGpuCompile(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAccelGpuInspect(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAccelGpuInvalidate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateBridgeDescribeCapabilities(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateBridgeOpenChannel(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateBridgeAuthenticate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateBridgeOpenSession(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateBridgeCloseSession(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateBridgeHealth(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateBridgeBeginTransaction(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateBridgeCommitTransaction(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateBridgeRollbackTransaction(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropCast(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateMaterializedView(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterView(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropView(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlRefreshMaterializedView(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropMaterializedView(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateType(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateTableAsQueryWithData(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateTableAsQueryWithNoData(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterType(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropType(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropTable(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateTrigger(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterTrigger(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropTrigger(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateProcedure(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterProcedure(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropProcedure(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateFunction(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterFunction(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropFunction(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreatePackage(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateSynonym(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateForeignTable(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateFdw(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropFdw(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropForeignTable(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropSynonym(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropPackage(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterPackage(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterSequence(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropSequence(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateTemporaryTable(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropTemporaryTable(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlRenameObjectVector(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlRenameObject(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateSchema(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult RecoverDdlCreateSchema(
      const ParserSessionContext&,
      const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateOrReplaceSrs(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropSrs(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateRewriteRule(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterRewriteRule(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropRewriteRule(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlValidateConstraint(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityCreatePrivilegeTemplate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityCreateUser(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityAlterUser(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityCreateRole(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityDropRole(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityAlterRole(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityCreatePolicy(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityDropPolicy(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityAlterPrivilegeTemplate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityDropPrivilegeTemplate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDatabaseCreateTemplateClone(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateAggregate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterAggregate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropAggregate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlPurgeSystemHistory(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlSetIndexOptimizerEligibility(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlSetTableTypeEnforcement(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDatabaseSerializeLogicalSnapshot(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDatabaseDeserializeLogicalSnapshot(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateMacro(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateDictionary(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropDictionary(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterDictionary(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateContinuousView(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterContinuousView(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropContinuousView(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDmlAsyncInsertSubmit(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDmlAsyncInsertStatus(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDmlCounterAdd(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDmlConditionalMutate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDmlTimeseriesSchemaWrite(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlTimeseriesSeriesCardinalityPolicy(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateTimeseriesValueCache(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlAlterTimeseriesValueCache(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropTimeseriesValueCache(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDmlAsyncInsertCancel(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropMacro(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAdminRegisterExternalRelationResolver(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAdminUnregisterExternalRelationResolver(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateTable(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlCreateIndex(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateDdlDropIndex(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateAggregate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateGroup(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityCreateGroupMapping(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityDropGroupMapping(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityGrant(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityRevoke(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityAlterPolicy(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityDropUser(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityAuthenticate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSecurityDeauthenticate(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult SessionRoleSwitch(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult SessionSettingSet(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult ContextSet(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult ContextUnset(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult ContextGet(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult SessionSettingReset(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult SessionSettingGet(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult SessionDefaultQualifierSet(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult SessionDiscard(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult SessionSnapshotHandle(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateSort(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateLimit(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateWindow(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerVariableBindingResult CoordinateReturnResultSet(const ParserSessionContext&,const std::vector<std::uint8_t>&) const;
  ServerPreparedParameterFinalizeResult FinalizePreparedParameterSubmission(
      const ParserSessionContext& session,
      const ParameterExecutionCoordination& coordination,
      const std::vector<std::uint8_t>& canonical_sbpt,
      const ParserStatementContext& preliminary_context) const;
  ServerExecutionResult ExecuteSblr(const ParserSessionContext& session,
                                    std::string_view encoded_sblr_envelope,
                                    bool cursor_requested = false) const;
  ServerExecutionResult ExecuteSblrRouted(
      const ParserSessionContext& session,
      std::string_view encoded_sblr_envelope,
      const ParserTransactionRouting& transaction,
      bool cursor_requested = false) const;
  ServerExecutionResult ExecuteSblrWithDataPacket(
      const ParserSessionContext& session,
      std::string_view encoded_sblr_envelope,
      const std::vector<std::uint8_t>& data_packet,
      bool cursor_requested = false) const;
  ServerExecutionResult ExecuteSblrWithDataPacketRouted(
      const ParserSessionContext& session,
      std::string_view encoded_sblr_envelope,
      const std::vector<std::uint8_t>& data_packet,
      const ParserTransactionRouting& transaction,
      bool cursor_requested = false) const;
  ServerExecutionResult ExecuteCanonicalSblrWithDataPacket(
      const ParserSessionContext& session,
      const ParserStatementContext& statement_context,
      const ParserCanonicalSblrSubmission& submission,
      const std::vector<std::uint8_t>& data_packet,
      bool cursor_requested = false) const;
  ServerPrepareSblrResult PrepareSblr(const ParserSessionContext& session,
                                      std::string_view encoded_sblr_envelope) const;
  ServerPrepareSblrResult PrepareStmt(const ParserSessionContext& session,
                                      std::string_view encoded_sblr_envelope) const;
  ServerPrepareSblrResult PrepareStmtCanonical(const ParserSessionContext& session,
                                               const ParserCanonicalSblrSubmission& submission) const;
  ServerPrepareSblrResult PrepareSblrRouted(
      const ParserSessionContext& session,
      std::string_view encoded_sblr_envelope,
      const ParserTransactionSelector& transaction) const;
  ServerExecutionResult ExecutePreparedSblr(const ParserSessionContext& session,
                                            const scratchbird::core::platform::Uuid& prepared_statement_uuid,
                                            std::string_view encoded_sblr_envelope = {},
                                            const std::vector<std::uint8_t>& data_packet = {},
                                            bool cursor_requested = false) const;
  ServerExecutionResult ExecutePreparedSblrRouted(
      const ParserSessionContext& session,
      const scratchbird::core::platform::Uuid& prepared_statement_uuid,
      const ParserTransactionSelector& transaction,
      std::string_view encoded_sblr_envelope = {},
      const std::vector<std::uint8_t>& data_packet = {},
      bool cursor_requested = false) const;
  ServerClosePreparedSblrResult ClosePreparedSblr(
      const ParserSessionContext& session,
      const scratchbird::core::platform::Uuid& prepared_statement_uuid) const;
  ServerFetchResult FetchCursor(const ParserSessionContext& session,
                                const scratchbird::core::platform::Uuid& cursor_uuid,
                                const CursorStreamDescriptorV1& stream_descriptor,
                                std::uint64_t max_rows = 1,
                                std::uint64_t max_bytes = 0,
                                std::uint32_t fetch_flags = 0) const;
  ServerCloseCursorResult CloseCursor(const ParserSessionContext& session,
                                      const scratchbird::core::platform::Uuid& cursor_uuid) const;
  ServerCloseCursorResult CancelCursor(const ParserSessionContext& session,
                                       const scratchbird::core::platform::Uuid& cursor_uuid) const;
  ServerManagementResult Manage(const ParserSessionContext& session,
                                std::string_view operation_key,
                                const scratchbird::core::platform::Uuid& target_uuid = {},
                                std::string_view mode = {},
                                std::string_view audit_reason = {},
                                std::uint64_t timeout_ms = 30000,
                                bool include_history = false) const;
  bool DisconnectSession(const ParserSessionContext& session, MessageVectorSet* messages) const;

  // Deterministic neutral conformance hooks.  They expose only transport
  // identity stability; no parser-family or transaction semantics live here.
  [[nodiscard]] std::string V2ChannelCacheKeyForTest() const;
  [[nodiscard]] std::vector<std::uint8_t> V2HelloPayloadForTest() const;
  [[nodiscard]] std::vector<std::uint8_t>
  PreparedMetadataTransferV1HelloPayloadForTest() const;
  [[nodiscard]] std::vector<std::uint8_t>
  RelationDescriptorV3HelloPayloadForTest() const;
  [[nodiscard]] bool UsesDedicatedV2ChannelForTest() const;

 private:
  ServerExecutionResult ExecuteSblrWithRouting(
      const ParserSessionContext& session,
      const scratchbird::core::platform::Uuid& prepared_statement_uuid,
      std::string_view encoded_sblr_envelope,
      const std::vector<std::uint8_t>& data_packet,
      const ParserTransactionRouting& transaction,
      bool cursor_requested) const;

  bool SendHelloWithRequirements(bool require_transaction_routing_v2,
                                 bool* transaction_routing_v2_accepted,
                                 bool require_prepared_metadata_transfer_v1,
                                 bool* prepared_metadata_transfer_v1_accepted,
                                 bool require_relation_descriptor_projection_v3,
                                 bool* relation_descriptor_projection_v3_accepted,
                                 MessageVectorSet* messages) const;
  void EnableDedicatedV2Channel() const;
  [[nodiscard]] const std::string& ActiveSocketCacheKey() const;
  [[nodiscard]] const std::vector<std::uint8_t>& StableV2HelloPayload() const;
  [[nodiscard]] const std::vector<std::uint8_t>&
  StablePreparedMetadataTransferV1HelloPayload() const;
  [[nodiscard]] const std::vector<std::uint8_t>&
  StableRelationDescriptorV3HelloPayload() const;
  [[nodiscard]] const std::vector<std::uint8_t>&
  StablePreparedMetadataTransferRelationDescriptorV3HelloPayload() const;
  std::string endpoint_;
  std::unique_ptr<SbpsClientChannelState> channel_state_;
};

} // namespace scratchbird::parser::ipc
