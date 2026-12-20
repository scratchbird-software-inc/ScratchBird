// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "auth/auth_relay.hpp"
#include "cache/sblr_template_cache.hpp"
#include "ipc/sbps_client.hpp"
#include "metrics/parser_metrics.hpp"
#include "engine/sblr/sblr_variable_runtime.hpp"
#include "wire/cursor_response_state.hpp"

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <string_view>
#include <memory>
#include <utility>
#include <vector>

namespace scratchbird::parser::sbsql {

struct CstDocument;
class EmbeddedEngineClient;

struct CachedPublicNameResolution {
  core::platform::Uuid object_uuid;
  std::string canonical_name;
  std::string object_class;
  std::uint64_t catalog_epoch{0};
  std::uint64_t security_epoch{0};
};

struct StableCachedPublicNameResolution {
  std::string presented_name;
  bool quoted{false};
  std::string lookup_object_class;
  CachedPublicNameResolution resolved;
};

// Parser-local draft. Identity bytes bypass the scalar route-text grammar.
struct WireOperationRow {
  core::platform::Uuid row_uuid;
  std::vector<std::pair<std::string, std::optional<std::string>>> fields;
  // UUID cells contain exactly16 raw bytes; no SQL literal representation.
  std::vector<std::string> canonical_types;
  // True: row_uuid groups this draft's fields only; the engine allocates the
  // durable row UUID. False: an explicit existing requested row identity.
  bool allocate_row_identity = false;
};

struct WireOperationDraft {
  std::string text;
  core::platform::Uuid target_uuid;
  std::vector<WireOperationRow> rows;
  [[nodiscard]] std::size_t size() const {
    std::size_t bytes = text.size() + target_uuid.bytes.size();
    for (const auto& row : rows) {
      bytes += row.row_uuid.bytes.size();
      for (const auto& [name, value] : row.fields)
        bytes += name.size() + (value ? value->size() : 0);
    }
    return bytes;
  }
};

struct WireResponse {
  bool close{false};
  std::string text;
};

// Read-only conformance projection of the production renderer shared by
// immediate results and FETCH. This never admits or executes a statement.
bool DecodePublicResultRowsForTest(
    std::string_view payload, std::vector<std::uint32_t>* type_oids,
    std::vector<std::vector<std::optional<std::string>>>* rows);

enum class PreparedParameterPayloadEncoding : std::uint8_t {
  utf8_text = 0,
  binary = 1,
};

struct PreparedParameterWireValue {
  bool is_null{false};
  PreparedParameterPayloadEncoding encoding{
      PreparedParameterPayloadEncoding::binary};
  std::vector<std::uint8_t> raw_bytes;
  std::uint32_t public_type_metadata{0};
};

struct PreparedParameterCanonicalValue {
  bool accepted{false};
  bool is_null{false};
  std::vector<std::uint8_t> canonical_bytes;
  std::string diagnostic_code;
};

PreparedParameterCanonicalValue CanonicalizePreparedParameterWireValue(
    const PreparedParameterWireValue& value,
    const core::platform::Uuid& authenticated_descriptor_uuid,
    const core::platform::Uuid& authenticated_type_uuid,
    bool nullable);

// Opt-in, caller-owned observation of the final parser artifacts produced by
// RunPipeline.  This deliberately carries no statement receipt, native binding
// context, descriptor authority body, or other engine-owned handle.
struct SbsqlPipelineConformanceSummary {
  bool captured{false};
  bool bound{false};
  bool bound_has_errors{false};
  bool payload_nonempty{false};
  bool verifier_admitted{false};
  bool verifier_has_errors{false};
  bool has_descriptor_refs{false};
  bool has_read_right{false};
  bool has_syntax_authority{false};
  bool has_resolver_authority{false};
  std::uint32_t envelope_version{0};
  std::uint64_t catalog_epoch{0};
  std::uint64_t security_policy_epoch{0};
  std::uint64_t descriptor_epoch{0};
  std::string bound_operation_family;
  std::string bound_sblr_operation_key;
  std::string bound_surface_key;
  std::string operation_family;
  std::string operation_id;
  std::string sblr_operation_key;
  std::string sblr_opcode;
  std::string surface_key;
  std::string command_family;
  std::string result_shape_key;
  std::string diagnostic_shape_key;
  std::string resource_contract_key;
  std::vector<core::platform::Uuid> resolved_object_uuids;
};

// Caller-owned result for an authenticated compile-only pipeline pass.  The
// parser returns the exact engine-issued statement context together with the
// finalized canonical submission that would otherwise be dispatched.  This
// is used by compound statement-management operations such as PREPARE and
// EXECUTE DIRECT; it does not execute the nested statement or transfer the
// private receipt out of the server/engine boundary.
struct SbsqlCanonicalCompileOutput {
  bool captured{false};
  ipc::ParserStatementContext statement_context;
  ipc::ParserCanonicalSblrSubmission submission;
  std::string operation_id;
  std::string operation_family;
  std::string result_shape_key;
};

// Caller-owned observation of a canonical container only after the server has
// accepted and executed that exact submission.  This carries no private
// statement receipt, binding context, descriptor authority, or result
// authority and exists solely for public carrier/reversal conformance.
struct SbsqlCanonicalExecutionObservation {
  bool captured{false};
  bool external_source_artifact{false};
  std::string operation_id;
  std::vector<std::uint8_t> canonical_container_bytes;
  std::vector<std::uint8_t> canonical_execution_envelope_bytes;
  std::vector<std::uint8_t> external_source_artifact_bytes;
};

class SbsqlTestWireSession {
 public:
  SbsqlTestWireSession(ParserConfig config, ParserMetrics* metrics, SblrTemplateCache* cache);
  ~SbsqlTestWireSession();
  // Explicit owners must await server cleanup before handing work to a new
  // session. Destruction only closes the transport; it is not a cleanup ack.
  bool DisconnectExecutionRoute(MessageVectorSet* messages);
  WireResponse HandleLine(std::string_view line);
  int ServeFd(std::intptr_t fd);
  // SB_SBWP_NOTICE_FRAME (2027-01-08; text slice 4 part 3): turns the parser-injected CAST(NULL AS text) on or off for this session. The SBWP startup calls it with whether the client
  // negotiated the Notice feature (bit 25), the one place production turns it on: the defaulting is only admitted where the client is told of it. Default OFF (the member's comment).
  void AdmitUntypedNullTextDefault(bool admitted) { untyped_null_text_default_ = admitted; }
  PipelineResult RunPipeline(std::string_view sql,
                             bool submit,
                             bool cursor_requested = false,
                             std::uint64_t stream_row_count = 0,
                             bool autocommit_emulation = false,
                             const std::vector<PreparedParameterWireValue>&
                                 parameter_values = {},
                             const ipc::ParameterExecutionCoordination*
                                 parameter_coordination = nullptr,
                             bool parameter_prepare_only = false,
                             ipc::PreparedParameterReference*
                                 prepared_parameter_output = nullptr,
                             const core::platform::Uuid& expected_prepared_uuid = {},
                             std::uint64_t expected_prepared_generation = 0,
                             const ipc::VariableFrameCoordination*
                                 variable_coordination = nullptr,
                             const scratchbird::engine::sblr::SblrVariableFrameBeginResultV1*
                                 variable_frame = nullptr,
                             SbsqlPipelineConformanceSummary*
                                 conformance_summary = nullptr,
                             SbsqlCanonicalCompileOutput*
                                 canonical_compile_output = nullptr,
                             SbsqlCanonicalExecutionObservation*
                                 canonical_execution_observation = nullptr,
                             bool external_source_artifact = false);
  PipelineResult RunSourceArtifactContainerForWire(
      SbsqlCanonicalExecutionObservation* observation,
      std::string_view sql = "BEGIN TRANSACTION");
  PipelineResult RunSourceArtifactExternalReferenceForWire(
      SbsqlCanonicalExecutionObservation* observation,
      std::string_view sql = "BEGIN TRANSACTION");
  PipelineResult RunVariableForWire(std::string_view sql,
                                    bool cursor_requested = false);
  PipelineResult RunSourceMapForWire();
  PipelineResult RunErrorVectorForWire();
  PipelineResult RunAutonomousFrameForWire();
  PipelineResult RunReservationReleaseForWire();
  PipelineResult RunTemporaryInstanceCleanupForWire();
  PipelineResult RunShowVersionForWire();
  PipelineResult RunShowWaitEventsForWire();
  PipelineResult RunCursorOpenForWire();
  PipelineResult RunCursorFetchForWire();
  PipelineResult RunCursorCloseForWire();
  PipelineResult RunReadByKeyForWire();
  PipelineResult RunReadRangeForWire();
  PipelineResult RunReadStreamForWire();
  PipelineResult RunResultSetPassForWire();
  PipelineResult RunAccessCursorOpenForWire();
  PipelineResult RunAccessCursorFetchForWire();
  PipelineResult RunAccessCursorCloseForWire();
  PipelineResult RunInsertForWire();
  PipelineResult RunUpdateForWire();
  PipelineResult RunDeleteForWire();
  PipelineResult RunMergeForWire();
  PipelineResult RunTableTruncateForWire();
  PipelineResult RunTableAnalyzeForWire();
  PipelineResult RunBulkImportStreamForWire();
  PipelineResult BeginBulkImportStreamForWire(
      std::string_view command_surface_id,
      const std::vector<std::pair<std::string, bool>>& target_name_atoms,
      bool autocommit_emulation = false);
  PipelineResult AppendBulkImportStreamChunkForWire(
      const std::vector<std::uint8_t>& payload);
  PipelineResult SealAndExecuteBulkImportStreamForWire();
  void AcknowledgeBulkImportStreamCompletionForWire();
  void AbandonBulkImportStreamForWire();
  [[nodiscard]] bool HasHeldBulkImportStreamForWire() const;
  PipelineResult RunBulkExportStreamForWire();
  PipelineResult RunStatementBatchForWire();
  PipelineResult RunAtomicCasForWire();
  PipelineResult RunAtomicRmwForWire();
  PipelineResult RunAdvisoryLockForWire();
  PipelineResult RunAdvisoryLockReleaseForWire();
  PipelineResult RunFunctionCallForWire();
  PipelineResult RunOperatorCallForWire();
  PipelineResult RunCastForWire();
  PipelineResult RunCompareForWire();
  PipelineResult RunDomainOperationForWire();
  PipelineResult RunUdrInvokeForWire();
  PipelineResult RunProcedureInvokeForWire(
      std::string_view sql,
      bool autocommit_emulation = false);
  void AcknowledgeProcedureInvokeCompletionForWire();
  [[nodiscard]] bool HasHeldProcedureInvokeForWire() const;
  PipelineResult RunFunctionInvokeForWire();
  PipelineResult RunAggregateInvokeForWire();
  PipelineResult RunSequenceNextvalForWire();
  PipelineResult RunSequenceCurrvalForWire();
  PipelineResult RunSequenceSetvalForWire();
  PipelineResult RunQueryNumericForWire();
  PipelineResult RunQueryEvaluateAdvancedDatatypeFamilyForWire();
  PipelineResult RunProjectForWire();
  PipelineResult RunShowObjectDetailForWire(
      std::string_view sql = "SHOW TABLE app.customers;",
      bool autocommit_emulation = false);
  PipelineResult RunNameResolveForWire(
      std::string_view sql = "RESOLVE NAME app.customers AS table;",
      bool autocommit_emulation = false);
  PipelineResult RunOptimizerStatsReadForWire(
      std::string_view sql = "OPTIMIZER STATS READ;",
      bool autocommit_emulation = false);
  PipelineResult RunOptimizerStatsDropForWire(
      std::string_view sql = "OPTIMIZER STATS DROP;",
      bool autocommit_emulation = false);
  PipelineResult RunParseTextForWire(
      std::string_view sql =
          "PARSE TEXT sbsql.builtin.recovery.en 'SELECT 1;' WITH "
          "MAX_BYTES 4096 MAX_DEPTH 64 ALLOW_DONOR_EXTENSIONS FALSE;",
      bool autocommit_emulation = false);
  PipelineResult RunCatalogEpochCheckForWire(
      std::string_view sql = "CATALOG EPOCH CHECK;",
      bool autocommit_emulation = false);
  PipelineResult RunDatabaseAttachForWire(
      std::string_view sql =
          "DATABASE ATTACH REGISTERED CURRENT AS workplan_attachment READ "
          "ONLY;",
      bool autocommit_emulation = false);
  PipelineResult RunDatabaseDetachForWire();
  PipelineResult RunDatabaseCheckpointForWire();
  PipelineResult RunDatabaseVacuumForWire();
  PipelineResult RunDatabaseAlterForWire();
  PipelineResult RunLifecycleCreateDatabaseForWire();
  // SEARCH_KEY: SB_CREATE_DATABASE_TEXT (owner 2026-12-20). CREATE DATABASE text, taken BEFORE lowering (it is not a statement
  // in the session's transaction; the SBLR session form stays refused, Q125): parsed (lifecycle/create_database_route.hpp), then
  // routed - an embedded client with no database open: the standalone create in this process (P1); a session authenticated to a
  // server over SBPS: the server's detached create (P2). Both run plan -> SBsql rule -> create. An embedded client WITH its
  // database open is refused SBSQL.CREATE_DATABASE.EMBEDDED_DATABASE_OPEN (neither of the two paths). RunPipeline calls this
  // first, before any phase trace (the text carries a password).
  PipelineResult RunCreateDatabaseText(std::string_view sql);
  PipelineResult RunLifecycleOpenDatabaseForWire();
  PipelineResult RunLifecycleAttachDatabaseForWire();
  PipelineResult RunLifecycleDetachDatabaseForWire();
  PipelineResult RunLifecycleEnterMaintenanceForWire();
  PipelineResult RunLifecycleExitMaintenanceForWire();
  PipelineResult RunLifecycleEnterRestrictedOpenForWire();
  PipelineResult RunLifecycleExitRestrictedOpenForWire();
  PipelineResult RunLifecycleInspectDatabaseForWire();
  PipelineResult RunLifecycleVerifyDatabaseForWire();
  PipelineResult RunLifecycleRepairDatabaseForWire();
  PipelineResult RunLifecycleShutdownDatabaseForWire();
  PipelineResult RunLifecycleShutdownForceForWire();
  PipelineResult RunLifecycleShutdownAcknowledgeForWire();
  PipelineResult RunLifecycleDropDatabaseForWire();
  PipelineResult RunReplConsumerSubscribeForWire();
  PipelineResult RunReplConsumerResumeForWire();
  PipelineResult RunReplConsumerPauseForWire();
  PipelineResult RunReplConsumerCancelForWire();
  PipelineResult RunReplCdcReceiveForWire();
  PipelineResult RunReplCdcAckForWire();
  PipelineResult RunRepl2pcPrewriteForWire();
  PipelineResult RunRepl2pcCommitForWire();
  PipelineResult RunRepl2pcCleanupForWire();
  PipelineResult RunRepl2pcResolveLockForWire();
  PipelineResult RunRepl2pcPessimisticLockForWire();
  PipelineResult RunRepl2pcPessimisticRollbackForWire();
  PipelineResult RunRepl2pcHeartbeatForWire();
  PipelineResult RunRepl2pcCheckStatusForWire();
  PipelineResult RunGraphTraverseForWire();
  PipelineResult RunGraphOptionalMatchForWire();
  PipelineResult RunGraphCreateForWire();
  PipelineResult RunGraphMergeForWire();
  PipelineResult RunGraphSetForWire();
  PipelineResult RunGraphRemoveForWire();
  PipelineResult RunGraphDeleteForWire();
  PipelineResult RunGraphDetachDeleteForWire();
  PipelineResult RunFulltextScoreForWire();
  PipelineResult RunFulltextPhraseScoreForWire();
  PipelineResult RunFulltextMultiFieldScoreForWire();
  PipelineResult RunFulltextRegexMatchForWire();
  PipelineResult RunFulltextWildcardMatchForWire();
  PipelineResult RunFulltextPrefixMatchForWire();
  PipelineResult RunFulltextAnalyzerApplyForWire();
  PipelineResult RunAggregateForWire();
  PipelineResult RunGroupForWire();
  PipelineResult RunSortForWire();
  PipelineResult RunLimitForWire();
  PipelineResult RunWindowForWire();
  PipelineResult RunReturnResultSetForWire();
  PipelineResult RunKvStructuredReadForWire();
  PipelineResult RunKvStructuredMutateForWire();
  PipelineResult RunKvStructuredScanForWire();
  PipelineResult RunKvStructuredStreamReadForWire();
  PipelineResult RunKvStructuredStreamAppendForWire();
  PipelineResult RunKvStructuredTimeseriesForWire();
  PipelineResult RunSystemConfigSetForWire();
  PipelineResult RunSystemConfigGetForWire();
  PipelineResult RunSystemConfigResetForWire();
  PipelineResult RunDdlCreateRuleForWire();
  PipelineResult RunDdlDropRuleForWire();
  PipelineResult RunDdlCreatePublicationForWire();
  PipelineResult RunDdlAlterPublicationForWire();
  PipelineResult RunDdlDropPublicationForWire();
  PipelineResult RunDdlCreateSubscriptionForWire();
  PipelineResult RunDdlAlterSubscriptionForWire();
  PipelineResult RunDdlDropSubscriptionForWire();
  PipelineResult RunDdlCreateOperatorForWire();
  PipelineResult RunDdlDropOperatorForWire();
  PipelineResult RunDdlDropOperatorFamilyForWire();
  PipelineResult RunDdlCreateOperatorClassForWire();
  PipelineResult RunDdlDropOperatorClassForWire();
  PipelineResult RunDdlCreateOperatorFamilyForWire();
  PipelineResult RunDdlAlterOperatorFamilyForWire();
  PipelineResult RunDdlDropCastForWire();
  PipelineResult RunDdlCreateExtensionForWire();
  PipelineResult RunDdlAlterExtensionForWire();
  PipelineResult RunDdlDropExtensionForWire();
  PipelineResult RunClusterCreatePlacementPolicyForWire();
  PipelineResult RunClusterAlterPlacementPolicyForWire();
  PipelineResult RunClusterDropPlacementPolicyForWire();
  PipelineResult RunVersionedBranchCreateForWire();
  PipelineResult RunVersionedBranchDeleteForWire();
  PipelineResult RunVersionedDiffForWire();
  PipelineResult RunVersionedTagForWire();
  PipelineResult RunVersionedRevertForWire();
  PipelineResult RunVersionedResetForWire();
  PipelineResult RunBitemporalAsOfForWire();
  PipelineResult RunVerifiableHistoryProveForWire();
  PipelineResult RunVerifyProofDescriptorForWire();
  PipelineResult RunVersionedMergeForWire();
  PipelineResult RunVersionedHashReadForWire();
  PipelineResult RunVersionedStatusReadForWire();
  PipelineResult RunAccelLlvmPolicySetForWire();
  PipelineResult RunAccelLlvmCompileForWire();
  PipelineResult RunAccelGpuCompileForWire();
  PipelineResult RunAccelLlvmInspectForWire();
  PipelineResult RunAccelLlvmInvalidateForWire();
  PipelineResult RunAccelGpuPolicySetForWire();
  PipelineResult RunAccelGpuInspectForWire();
  PipelineResult RunAccelGpuInvalidateForWire();
  PipelineResult RunBridgeDescribeCapabilitiesForWire();
  PipelineResult RunBridgeOpenChannelForWire();
  PipelineResult RunBridgeAuthenticateForWire();
  PipelineResult RunBridgeOpenSessionForWire();
  PipelineResult RunBridgeCloseSessionForWire();
  PipelineResult RunBridgeHealthForWire();
  PipelineResult RunBridgeBeginTransactionForWire();
  PipelineResult RunBridgeCommitTransactionForWire();
  PipelineResult RunBridgeRollbackTransactionForWire();
  PipelineResult RunDdlCreateDomainForWire();
  PipelineResult RunDdlAlterDomainForWire();
  PipelineResult RunDdlCreateViewForWire();
  PipelineResult RunDdlCreateMaterializedViewForWire();
  PipelineResult RunDdlAlterViewForWire();
  PipelineResult RunDdlDropViewForWire();
  PipelineResult RunDdlRefreshMaterializedViewForWire();
  PipelineResult RunDdlDropPackageForWire();
  PipelineResult RunDdlDropSynonymForWire();
  PipelineResult RunDdlDropForeignTableForWire();
  PipelineResult RunDdlAlterPackageForWire();
  PipelineResult RunDdlAlterSequenceForWire();
  PipelineResult RunDdlDropSequenceForWire();
  PipelineResult RunDdlDropMaterializedViewForWire();
  PipelineResult RunDdlCreateTypeForWire();
  PipelineResult RunDdlCreateTableAsQueryWithDataForWire();
  PipelineResult RunDdlCreateTableAsQueryWithNoDataForWire();
  PipelineResult RunDdlAlterTypeForWire();
  PipelineResult RunDdlDropTypeForWire();
  PipelineResult RunDdlDropTableForWire();
  PipelineResult RunGpuProfileDisableRefusalForWire();
  PipelineResult RunDiagnosticRefusalForWire();
  PipelineResult RunDiagnosticResetForWire();
  PipelineResult RunDescriptorTransformForWire();
  PipelineResult RunMigrationBeginDonorForWire();
  PipelineResult RunMigrationAlterForWire();
  PipelineResult RunShowMigrationForWire();
  PipelineResult RunMigrationCutoverForWire();
  PipelineResult RunMigrationRollbackForWire();
  PipelineResult RunMigrationRetainEvidenceForWire();
  PipelineResult RunInternalTriggerDispatchForWire();
  PipelineResult RunInternalExceptionRaiseForWire();
  PipelineResult RunInternalExceptionResignalForWire();
  PipelineResult RunDdlCreateTriggerForWire(
      std::string_view sql,
      bool autocommit_emulation = false);
  void AcknowledgeDdlCreateTriggerCompletionForWire();
  [[nodiscard]] bool HasHeldDdlCreateTriggerForWire() const;
  PipelineResult RunDdlAlterTriggerForWire(
      std::string_view sql,
      bool autocommit_emulation = false);
  void AcknowledgeDdlAlterTriggerCompletionForWire();
  [[nodiscard]] bool HasHeldDdlAlterTriggerForWire() const;
  PipelineResult RunDdlDropTriggerForWire(
      std::string_view sql,
      bool autocommit_emulation = false);
  void AcknowledgeDdlDropTriggerCompletionForWire();
  [[nodiscard]] bool HasHeldDdlDropTriggerForWire() const;
  PipelineResult RunDdlCreateProcedureForWire(
      std::string_view sql,
      bool autocommit_emulation = false);
  void AcknowledgeDdlCreateProcedureCompletionForWire();
  [[nodiscard]] bool HasHeldDdlCreateProcedureForWire() const;
  PipelineResult RunDdlAlterProcedureForWire();
  PipelineResult RunDdlDropProcedureForWire();
  PipelineResult RunDdlCreateFunctionForWire();
  PipelineResult RunDdlAlterFunctionForWire();
  PipelineResult RunDdlDropFunctionForWire();
  PipelineResult RunDdlCreatePackageForWire();
  PipelineResult RunDdlCreateSequenceForWire();
  PipelineResult RunDdlCreateTemporaryTableForWire();
  PipelineResult RunDdlDropTemporaryTableForWire();
  PipelineResult RunDdlRenameObjectVectorForWire();
  PipelineResult RunDdlRenameObjectForWire();
  PipelineResult RunDdlCreateSynonymForWire();
  PipelineResult RunDdlCreateForeignTableForWire();
  PipelineResult RunDdlCreateFdwForWire();
  PipelineResult RunDdlDropFdwForWire();
  PipelineResult RunDdlCreateOrReplaceSrsForWire();
  PipelineResult RunDdlDropSrsForWire();
  PipelineResult RunDdlCreateRewriteRuleForWire();
  PipelineResult RunDdlAlterRewriteRuleForWire();
  PipelineResult RunDdlDropRewriteRuleForWire();
  PipelineResult RunDdlValidateConstraintForWire();
  PipelineResult RunSecurityCreatePrivilegeTemplateForWire(
      std::string_view sql =
          "CREATE PRIVILEGE TEMPLATE future_readers_process_e2e "
          "ON FUTURE TABLES GRANT SELECT TO alice WITH GRANT OPTION;",
      bool autocommit_emulation = false);
  PipelineResult RunSecurityCreateUserForWire();
  PipelineResult RunSecurityCreateRoleForWire();
  PipelineResult RunSecurityDropRoleForWire();
  PipelineResult RunSecurityCreatePolicyForWire();
  PipelineResult RunSecurityDropPolicyForWire();
  PipelineResult RunSecurityAlterPolicyForWire(
      std::string_view sql = "ACTIVATE POLICY app_policy;",
      bool autocommit_emulation = false);
  void AcknowledgeSecurityAlterPolicyCompletionForWire();
  [[nodiscard]] bool HasHeldSecurityAlterPolicyForWire() const;
  PipelineResult RunSecurityDropUserForWire();
  PipelineResult RunSecurityAuthenticateForWire();
  PipelineResult RunSecurityDeauthenticateForWire();
  PipelineResult RunSessionRoleSwitchForWire();
  PipelineResult RunSessionSettingSetForWire();
  PipelineResult RunSessionSettingResetForWire();
  PipelineResult RunSessionSettingGetForWire();
  PipelineResult RunSessionDefaultQualifierSetForWire();
  PipelineResult RunSessionDiscardForWire();
  PipelineResult RunSessionSnapshotHandleForWire();
  PipelineResult RunContextSetForWire();
  PipelineResult RunContextUnsetForWire();
  PipelineResult RunContextGetForWire();
  PipelineResult RunStmtPrepareForWire();
  PipelineResult RunStmtPrepareCanonicalForWire();
  PipelineResult RunStmtExecuteForWire(bool cursor_requested = false);
  PipelineResult RunStmtExecuteDirectForWire(bool cursor_requested = false);
  PipelineResult RunStmtFreeForWire();
  PipelineResult RunStmtCancelForWire();
  PipelineResult RunParameterBindForWire();
  PipelineResult RunResultPageForWire();
  PipelineResult RunQueryExecuteForWire();
  PipelineResult RunQueryExplainForWire(
      std::string_view sql = "EXPLAIN SELECT 1;",
      bool autocommit_emulation = false);
  PipelineResult RunSecurityAlterRoleForWire();
  PipelineResult RunSecurityCreateGroupMappingForWire();
  PipelineResult RunSecurityDropGroupMappingForWire();
  PipelineResult RunSecurityGrantForWire();
  PipelineResult RunSecurityRevokeForWire();
  PipelineResult RunSecurityAlterUserForWire();
  PipelineResult RunSecurityAlterPrivilegeTemplateForWire();
  PipelineResult RunSecurityDropPrivilegeTemplateForWire();
  PipelineResult RunDatabaseCreateTemplateCloneForWire();
  PipelineResult RunDdlCreateAggregateForWire();
  PipelineResult RunDdlAlterAggregateForWire();
  PipelineResult RunDdlDropAggregateForWire();
  PipelineResult RunDdlPurgeSystemHistoryForWire();
  PipelineResult RunDdlSetIndexOptimizerEligibilityForWire();
  PipelineResult RunDdlSetTableTypeEnforcementForWire();
  PipelineResult RunDatabaseSerializeLogicalSnapshotForWire();
  PipelineResult RunDatabaseDeserializeLogicalSnapshotForWire();
  PipelineResult RunDdlCreateMacroForWire();
  PipelineResult RunDdlCreateDictionaryForWire();
  PipelineResult RunDdlDropDictionaryForWire();
  PipelineResult RunDdlAlterDictionaryForWire();
  PipelineResult RunDdlCreateContinuousViewForWire();
  PipelineResult RunDdlAlterContinuousViewForWire();
  PipelineResult RunDdlDropContinuousViewForWire();
  PipelineResult RunDmlAsyncInsertSubmitForWire();
  PipelineResult RunDmlAsyncInsertStatusForWire();
  PipelineResult RunDmlCounterAddForWire();
  PipelineResult RunDmlConditionalMutateForWire();
  PipelineResult RunDmlTimeseriesSchemaWriteForWire();
  PipelineResult RunDdlTimeseriesSeriesCardinalityPolicyForWire();
  PipelineResult RunDdlCreateTimeseriesValueCacheForWire();
  PipelineResult RunDdlAlterTimeseriesValueCacheForWire();
  PipelineResult RunDdlDropTimeseriesValueCacheForWire();
  PipelineResult RunDmlAsyncInsertCancelForWire();
  PipelineResult RunDdlDropMacroForWire();
  PipelineResult RunAdminRegisterExternalRelationResolverForWire();
  PipelineResult RunAdminUnregisterExternalRelationResolverForWire();
  PipelineResult RunDdlCreateSchemaForWire(
      std::string_view sql = "CREATE SCHEMA qa_schema;",
      bool autocommit_emulation = false,
      SbsqlCanonicalExecutionObservation* observation = nullptr,
      bool external_source_artifact = false);
  PipelineResult RecoverDdlCreateSchemaForWire(
      const std::vector<std::uint8_t>& canonical_recovery_request);
  [[nodiscard]] std::vector<std::uint8_t>
  DdlCreateSchemaRecoveryRequestForWire() const;
  void AcknowledgeDdlCreateSchemaCompletionForWire();
  [[nodiscard]] bool HasHeldDdlCreateSchemaForWire() const;
  PipelineResult RunDdlCreateTableForWire();
  PipelineResult RunDdlCreateIndexForWire();
  PipelineResult RunDdlDropIndexForWire();
  PipelineResult RunRetiredTransactionCommitReplayForWire();
  PipelineResult RunRetiredTransactionRollbackReplayForWire();
  PipelineResult RunRetiredSavepointReplayForWire();
  PipelineResult RunReleasedSavepointReplayForWire();
  PipelineResult RunReleaseParentSavepointForWire();
  PipelineResult RunRollbackParentSavepointForWire();
  PipelineResult RunRolledBackSavepointReplayForWire();
  PipelineResult RunRolledBackDescendantForWire();
  ipc::ServerPreparedParameterFinalizeResult PrepareParameterizedForWire(
      std::string_view sql);
  PipelineResult RunDirectParameterizedForWire(
      std::string_view sql,
      const std::vector<PreparedParameterWireValue>& parameter_values,
      bool cursor_requested = false);
  PipelineResult RunPreparedParameterizedForWire(
      std::string_view sql,
      const core::platform::Uuid& prepared_statement_uuid,
      std::uint64_t prepared_generation,
      const std::vector<PreparedParameterWireValue>& parameter_values,
      bool cursor_requested = false);
  PipelineResult RunSblrEnvelope(std::string_view encoded_sblr_envelope,
                                 bool cursor_requested = false);
  PipelineResult RunSblrEnvelopeWithDataPacket(
      std::string_view encoded_sblr_envelope,
      const std::vector<std::uint8_t>& data_packet,
      bool cursor_requested = false);
  PipelineResult RunCanonicalRouteTextEnvelopeForWire(
      std::string_view encoded_route_envelope,
      const std::vector<std::uint8_t>& data_packet = {},
      bool cursor_requested = false);
  PipelineResult RunCanonicalRouteTextEnvelopeForWire(
      const WireOperationDraft& draft,
      const std::vector<std::uint8_t>& data_packet = {},
      bool cursor_requested = false);
  ServerPrepareSblrResult PrepareSblrForWire(const WireOperationDraft& draft);
  ServerPrepareSblrResult PrepareSblrForWire(std::string_view encoded_sblr_envelope);
  PipelineResult RunPreparedSblrEnvelopeForWire(const core::platform::Uuid& prepared_statement_uuid,
                                                std::string_view encoded_sblr_envelope,
                                                const std::vector<std::uint8_t>& data_packet = {},
                                                bool cursor_requested = false);
  ServerFetchResult FetchCursorOnRoute(const core::platform::Uuid& cursor_uuid,
                                       std::uint64_t max_rows = 1,
                                       std::uint64_t max_bytes = 0,
                                       std::uint32_t fetch_flags = 0);
  ServerCloseCursorResult CloseCursorOnRoute(const core::platform::Uuid& cursor_uuid);
  ServerCloseCursorResult CancelCursorOnRoute(const core::platform::Uuid& cursor_uuid);
  PublicNameResolutionResult ResolvePublicNameForWire(std::string_view presented_name,
                                                      bool quoted,
                                                      std::string_view object_class);
  bool AuthenticateCredentials(const AuthCredentialEnvelope& credentials,
                               MessageVectorSet* messages);
  [[nodiscard]] const SessionContext& session() const { return session_; }

#if defined(SB_SBSQL_TEST_WIRE_SESSION_TEST_ACCESS)
  // SEARCH_KEY: SB_SBSQL_TEST_WIRE_SESSION_TEST_ACCESS (2026-12-12; the in-process route B test). TEST ONLY: a friend DECLARATION (it emits no
  // symbol and changes no layout) that lets one test-defined struct reach the session context and the embedded client; the production
  // build never defines the macro.
  friend struct SbsqlTestWireSessionTestAccess;
#endif
 private:
  struct HeldBulkImportStream;
  struct HeldDdlCreateSchema;
  struct HeldDdlCreateTrigger;
  struct HeldDdlAlterTrigger;
  struct HeldDdlDropTrigger;
  struct HeldDdlCreateProcedure;
  struct HeldProcedureInvoke;
  struct HeldSecurityAlterPolicy;

  ParserConfig config_;
  ParserMetrics* metrics_;
  SblrTemplateCache* cache_;
  SessionContext session_;
  // SB_SBSQL_TOP_LEVEL_BARE_NULL_PARSER_CAST (2027-01-06, text slice 3): the parser-injected CAST(NULL AS text) for a top-level bare NULL and an all-NULL VALUES column. OFF BY DEFAULT and set by NO production path:
  // the spec annotation requires the defaulting to be VISIBLE to the user, and no informational channel reaches the client end to end (SBWP sends no notice frame with a result; see the slice-3 report). Only the
  // test seam SbsqlTestWireSessionTestAccess turns it on, so the built mechanism is tested while the production routes keep the old refusal (DATATYPE.CONTEXT_REQUIRED / SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED).
  // UPDATE 2027-01-08 (text slice 4 part 3): the informational channel now exists (the SBWP Notice frame, feature bit 25); AdmitUntypedNullTextDefault turns the option on for a session whose client negotiated it. A session
  // that did not (the line protocol never does) keeps the old refusal.
  bool untyped_null_text_default_{false};
  core::platform::Uuid last_cursor_uuid_;
  std::uint64_t next_anonymous_parameter_name_{1};
  std::unique_ptr<EmbeddedEngineClient> embedded_client_;
  std::unique_ptr<SbpsClient> server_client_;
  std::unique_ptr<HeldBulkImportStream> held_bulk_import_stream_;
  std::unique_ptr<HeldDdlCreateSchema> held_ddl_create_schema_;
  std::unique_ptr<HeldDdlCreateTrigger> held_ddl_create_trigger_;
  std::unique_ptr<HeldDdlAlterTrigger> held_ddl_alter_trigger_;
  std::unique_ptr<HeldDdlDropTrigger> held_ddl_drop_trigger_;
  std::unique_ptr<HeldDdlCreateProcedure> held_ddl_create_procedure_;
  std::unique_ptr<HeldProcedureInvoke> held_procedure_invoke_;
  std::unique_ptr<HeldSecurityAlterPolicy> held_security_alter_policy_;
  std::map<std::string, CachedPublicNameResolution> name_resolution_cache_;
  std::vector<std::uint8_t> admitted_transaction_handle_;
  std::vector<std::uint8_t> retired_transaction_handle_;
  bool replaying_transaction_handle_{false};
  std::vector<std::uint8_t> admitted_savepoint_descriptor_;
  std::vector<std::uint8_t> retired_savepoint_descriptor_;
  std::vector<std::uint8_t> admitted_savepoint_handle_;
  CursorResponseState cursor_response_state_;
  // Name-resolution cache only. Values are engine-issued binary handles;
  // engine validation remains authoritative for lifetime and rollback.
  std::map<std::string, std::vector<std::uint8_t>> named_savepoint_handles_;
  bool testing_savepoint_handle_override_{false};
  std::vector<std::uint8_t> parent_savepoint_handle_;
  std::vector<std::uint8_t> descendant_savepoint_handle_;
  std::map<std::string,
           std::pair<std::uint64_t, std::vector<std::uint8_t>>>
      savepoint_refresh_authorities_;
  std::vector<std::uint8_t> retired_savepoint_release_operand_;
  bool replaying_savepoint_release_{false};
  std::vector<std::uint8_t> retired_savepoint_rollback_operand_;
  bool replaying_savepoint_rollback_{false};
  bool replaying_savepoint_descriptor_{false};
  std::deque<std::string> name_resolution_lru_;
  std::map<std::string, StableCachedPublicNameResolution>
      stable_relation_name_resolution_cache_;
  std::map<core::platform::Uuid, ipc::CursorStreamDescriptorV1> cursor_stream_descriptors_;
  std::map<core::platform::Uuid, ipc::ParserStatementContext>
      cursor_statement_contexts_;
  std::map<std::string, ipc::PreparedParameterReference>
      prepared_parameter_bindings_;
  std::deque<std::string> stable_relation_name_resolution_lru_;

  bool FinalizeSuccessfulAutocommitForWire(PipelineResult* statement_result);
  bool HasExecutionRoute() const;
  ServerExecutionResult ExecuteSblrOnRoute(std::string_view encoded_sblr_envelope,
                                           bool cursor_requested = false);
  ServerExecutionResult ExecuteSblrOnRouteWithDataPacket(
      std::string_view encoded_sblr_envelope,
      const std::vector<std::uint8_t>& data_packet,
      bool cursor_requested = false);
  PublicNameResolutionResult ResolveNameOnRoute(std::string_view presented_name,
                                                bool quoted,
                                                std::string_view object_class);
  PublicNameResolutionResult ResolveNameOnRouteUncached(std::string_view presented_name,
                                                        bool quoted,
                                                        std::string_view object_class);
  void ClearNameResolutionCache(bool preserve_stable_relation_names = false);
  void RehydrateStableRelationNameResolutionCache();
  void StoreNameResolutionCacheEntry(std::string_view presented_name,
                                     bool quoted,
                                     std::string_view object_class,
                                     const core::platform::Uuid& object_uuid,
                                     std::string_view canonical_name,
                                     std::uint64_t catalog_epoch,
                                     std::uint64_t security_epoch,
                                     std::string_view resolved_object_class = {});
  void SeedCreatedDdlNameResolutionCache(const CstDocument& cst,
                                         const PipelineResult& result);
  PipelineResult RunNamedStmtPrepareForWire(
      std::string_view original_sql,
      std::string_view statement_name,
      bool statement_name_quoted,
      std::string_view nested_sql,
      const SbsqlCanonicalCompileOutput* precompiled = nullptr,
      const std::vector<std::uint8_t>* declared_parameter_type_demands =
          nullptr);
  ipc::ServerPreparedParameterFinalizeResult
  PrepareParameterizedNamedForWire(
      std::string_view original_sql,
      std::string_view nested_sql,
      std::string_view statement_name,
      bool statement_name_quoted,
      const std::vector<std::string>& declared_parameter_types,
      PipelineResult* named_prepare_result);
  PipelineResult RunNamedStmtExecuteDirectForWire(
      std::string_view original_sql,
      std::string_view nested_sql,
      bool cursor_requested,
      bool autocommit_emulation);
  PipelineResult RunNamedStmtExecuteForWire(
      std::string_view original_sql,
      std::string_view statement_name,
      bool statement_name_quoted,
      bool cursor_requested,
      bool autocommit_emulation);
  PipelineResult RunNamedStmtFreeForWire(
      std::string_view original_sql,
      std::string_view statement_name,
      bool statement_name_quoted);
  PipelineResult RunNamedStmtCancelForWire(
      std::string_view original_sql,
      std::string_view statement_name,
      bool statement_name_quoted,
      std::uint8_t reason,
      std::uint8_t mode,
      std::uint64_t deadline_monotonic_ns);
  PipelineResult RunNamedParameterBindForWire(
      std::string_view original_sql,
      std::string_view statement_name,
      bool statement_name_quoted,
      const std::vector<PreparedParameterWireValue>& values);
  int ServeSbwp(std::intptr_t fd);
};

} // namespace scratchbird::parser::sbsql
