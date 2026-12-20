// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_SERVER_IPC_FOUNDATION_SBPS

#pragma once

#include "diagnostics.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace scratchbird::server::sbps {

constexpr std::uint32_t kFrameMagic = 0x53504253;  // SBPS
constexpr std::uint32_t kMessageVectorMagic = 0x564d4253;  // SBMV
constexpr std::uint16_t kHeaderBytes = 96;
constexpr std::uint16_t kProtocolMajor = 1;
constexpr std::uint16_t kProtocolMinor = 0;
constexpr std::uint16_t kProtocolMajorMinSupported = 1;
constexpr std::uint16_t kProtocolMajorMaxSupported = 1;
constexpr std::uint16_t kProtocolMinorMinSupported = 0;
constexpr std::uint16_t kProtocolMinorMaxSupported = 0;
constexpr std::uint32_t kAllowedFrameFlags = 0x000003ff;
constexpr std::uint32_t kFlagResponse = 1u << 0;
constexpr std::uint32_t kFlagError = 1u << 1;
constexpr std::uint32_t kFlagFinal = 1u << 2;
constexpr std::uint32_t kFlagPayloadChunk = 1u << 3;
constexpr std::uint32_t kSchemaNone = 0;
constexpr std::uint32_t kSchemaHelloRequestV1 = 1001;
constexpr std::uint32_t kSchemaHelloAcceptV1 = 1002;
// Core `SBPS-PAYLOAD-TLV1` typed result schemas. These names are aliases for
// the shared parser/server payload codec and never identify the legacy
// string-row result schemas 4004/4006/4012.
constexpr std::uint32_t kSchemaPsExecuteResultV1 = 1043;
constexpr std::uint32_t kSchemaPsFetchResultV1 = 1045;
static_assert(kSchemaPsExecuteResultV1 == 1043);
static_assert(kSchemaPsFetchResultV1 == 1045);
constexpr std::uint32_t kSchemaMessageVectorSetV1 = 2001;
constexpr std::uint32_t kSchemaManagementRequestV1 = 6001;
constexpr std::uint32_t kSchemaManagementResponseV1 = 6002;
constexpr std::uint32_t kSchemaResolveNameRequestV1 = 7001;
constexpr std::uint32_t kSchemaResolveNameResultV1 = 7002;
constexpr std::uint32_t kSchemaResolveNameRequestV2 = 7005;
constexpr std::uint32_t kSchemaResolveNameResultV2 = 7006;
constexpr std::uint32_t kSchemaResolveNameRequestV3 = 7007;
constexpr std::uint32_t kSchemaResolveNameResultV3 = 7008;
constexpr std::uint32_t kSchemaAcquireStatementContextRequestV1 = 7011;
constexpr std::uint32_t kSchemaAcquireStatementContextResultV1 = 7012;
constexpr std::uint32_t kSchemaAcquireStatementContextRequestV2 = 7013;
constexpr std::uint32_t kSchemaAcquireStatementContextResultV2 = 7014;
constexpr std::uint32_t kSchemaAcquireStatementContextRequestV3 = 7015;
constexpr std::uint32_t kSchemaAcquireStatementContextResultV3 = 7016;
constexpr std::uint32_t kSchemaAcquireStatementContextRequestV4 = 7017;
constexpr std::uint32_t kSchemaAcquireStatementContextResultV4 = 7018;
constexpr std::uint32_t kSchemaAcquireStatementContextRequestV5 = 7019;
constexpr std::uint32_t kSchemaAcquireStatementContextResultV5 = 7020;
constexpr std::uint32_t kSchemaAcquireStatementContextRequestV6 = 7021;
constexpr std::uint32_t kSchemaAcquireStatementContextResultV6 = 7022;
constexpr std::uint32_t kSchemaAcquireStatementContextRequestV7 = 7023;
constexpr std::uint32_t kSchemaAcquireStatementContextResultV7 = 7024;
constexpr std::uint32_t kSchemaAcquireStatementContextRequestV8 = 7025;
constexpr std::uint32_t kSchemaAcquireStatementContextResultV8 = 7026;
constexpr std::uint32_t kSchemaAcquireStatementContextRequestV9 = 7027;
constexpr std::uint32_t kSchemaAcquireStatementContextResultV9 = 7028;
constexpr std::uint32_t kSchemaAcquireStatementContextRequestV10 = 7029;
constexpr std::uint32_t kSchemaAcquireStatementContextResultV10 = 7030;
constexpr std::uint32_t kSchemaAcquireStatementContextRequestV11 = 7031;
constexpr std::uint32_t kSchemaAcquireStatementContextResultV11 = 7032;
constexpr std::uint32_t kSchemaNegotiateLiteralDescriptorsRequestV1 = 7033;
constexpr std::uint32_t kSchemaNegotiateLiteralDescriptorsResultV1 = 7034;
constexpr std::uint32_t kSchemaFinalizeLiteralBindingRequestV1 = 7035;
constexpr std::uint32_t kSchemaFinalizeLiteralBindingResultV1 = 7036;
constexpr std::uint32_t kSchemaExecuteCanonicalSblrV1 = 4015;
constexpr std::uint32_t kSchemaExecuteCanonicalSblrLiteralV1 = 4016;
constexpr std::uint32_t kSchemaNegotiateParameterDescriptorsRequestV1 = 7037;
constexpr std::uint32_t kSchemaNegotiateParameterDescriptorsResultV1 = 7038;
constexpr std::uint32_t kSchemaFinalizeParameterBindingRequestV1 = 7039;
constexpr std::uint32_t kSchemaFinalizeParameterBindingResultV1 = 7040;
constexpr std::uint32_t kSchemaBeginParameterExecutionCoordinationRequestV1 = 7041;
constexpr std::uint32_t kSchemaBeginParameterExecutionCoordinationResultV1 = 7042;
constexpr std::uint32_t kSchemaAcquireParameterStatementContextRequestV1 = 7043;
constexpr std::uint32_t kSchemaFinalizePreparedSblrParameterRequestV1 = 7044;
constexpr std::uint32_t kSchemaFinalizePreparedSblrParameterResultV1 = 7045;
constexpr std::uint32_t kSchemaExecuteCanonicalSblrParameterV1 = 4017;
constexpr std::uint32_t kSchemaExecuteCanonicalSblrVariableV1 = 4018;
constexpr std::uint32_t kSchemaNegotiateVariableDescriptorsRequestV1 = 7050;
constexpr std::uint32_t kSchemaNegotiateVariableDescriptorsResultV1 = 7051;
constexpr std::uint32_t kSchemaFinalizeVariableBindingRequestV1 = 7052;
constexpr std::uint32_t kSchemaFinalizeVariableBindingResultV1 = 7053;
constexpr std::uint32_t kSchemaBeginVariableFrameRequestV1 = 7054;
constexpr std::uint32_t kSchemaBeginVariableFrameResultV1 = 7055;
constexpr std::uint32_t kSchemaAcquireVariableStatementContextRequestV1 = 7056;
constexpr std::uint32_t kSchemaCloseVariableFrameRequestV1 = 7057;
constexpr std::uint32_t kSchemaCloseVariableFrameResultV1 = 7058;
constexpr std::uint32_t kSchemaAssignVariableValuesRequestV1 = 7059;
constexpr std::uint32_t kSchemaAssignVariableValuesResultV1 = 7060;
constexpr std::uint32_t kSchemaIssueSourceMapRequestV1 = 7061;
constexpr std::uint32_t kSchemaIssueSourceMapResultV1 = 7062;
constexpr std::uint32_t kSchemaIssueErrorVectorRequestV1 = 7063;
constexpr std::uint32_t kSchemaIssueErrorVectorResultV1 = 7064;
constexpr std::uint32_t kSchemaReserveSavepointRequestV1 = 7065;
constexpr std::uint32_t kSchemaReserveSavepointResultV1 = 7066;
constexpr std::uint32_t kSchemaReserveAutonomousFrameRequestV1 = 7067;
constexpr std::uint32_t kSchemaReserveAutonomousFrameResultV1 = 7068;
constexpr std::uint32_t kSchemaCoordinateReservationReleaseRequestV1 = 7069;
constexpr std::uint32_t kSchemaCoordinateReservationReleaseResultV1 = 7070;
constexpr std::uint32_t kSchemaCoordinateTemporaryInstanceCleanupRequestV1 = 7071;
constexpr std::uint32_t kSchemaCoordinateTemporaryInstanceCleanupResultV1 = 7072;
constexpr std::uint32_t kSchemaCoordinateCursorOpenRequestV1 = 7073;
constexpr std::uint32_t kSchemaCoordinateCursorOpenResultV1 = 7074;
constexpr std::uint32_t kSchemaCoordinateReadByKeyRequestV1 = 7075;
constexpr std::uint32_t kSchemaCoordinateReadByKeyResultV1 = 7076;
constexpr std::uint32_t kSchemaCoordinateReadRangeRequestV1 = 7077;
constexpr std::uint32_t kSchemaCoordinateReadRangeResultV1 = 7078;
constexpr std::uint32_t kSchemaCoordinateReadStreamRequestV1 = 7079;
constexpr std::uint32_t kSchemaCoordinateReadStreamResultV1 = 7080;
constexpr std::uint32_t kSchemaCoordinateResultSetPassRequestV1 = 7081;
constexpr std::uint32_t kSchemaCoordinateResultSetPassResultV1 = 7082;
constexpr std::uint32_t kSchemaCoordinateAccessCursorOpenRequestV1 = 7083;
constexpr std::uint32_t kSchemaCoordinateAccessCursorOpenResultV1 = 7084;
constexpr std::uint32_t kSchemaCoordinateAccessCursorFetchRequestV1 = 7085;
constexpr std::uint32_t kSchemaCoordinateAccessCursorFetchResultV1 = 7086;
constexpr std::uint32_t kSchemaCoordinateAccessCursorCloseRequestV1 = 7087;
constexpr std::uint32_t kSchemaCoordinateAccessCursorCloseResultV1 = 7088;
constexpr std::uint32_t kSchemaCoordinateInsertRequestV1 = 7089;
constexpr std::uint32_t kSchemaCoordinateInsertResultV1 = 7090;
constexpr std::uint32_t kSchemaCoordinateUpdateRequestV1 = 7091;
constexpr std::uint32_t kSchemaCoordinateUpdateResultV1 = 7092;
constexpr std::uint32_t kSchemaCoordinateDeleteRequestV1 = 7093;
constexpr std::uint32_t kSchemaCoordinateDeleteResultV1 = 7094;
constexpr std::uint32_t kSchemaCoordinateMergeRequestV1 = 7095;
constexpr std::uint32_t kSchemaCoordinateMergeResultV1 = 7096;
constexpr std::uint32_t kSchemaCoordinateTableTruncateRequestV1 = 7097;
constexpr std::uint32_t kSchemaCoordinateTableTruncateResultV1 = 7098;
constexpr std::uint32_t kSchemaCoordinateTableAnalyzeRequestV1 = 7099;
constexpr std::uint32_t kSchemaCoordinateTableAnalyzeResultV1 = 7100;
constexpr std::uint32_t kSchemaCoordinateBulkImportStreamRequestV1 = 7101;
constexpr std::uint32_t kSchemaCoordinateBulkImportStreamResultV1 = 7102;
constexpr std::uint32_t kSchemaCoordinateBulkExportStreamRequestV1 = 7103;
constexpr std::uint32_t kSchemaCoordinateBulkExportStreamResultV1 = 7104;
constexpr std::uint32_t kSchemaCoordinateStatementBatchRequestV1 = 7105;
constexpr std::uint32_t kSchemaCoordinateStatementBatchResultV1 = 7106;
constexpr std::uint32_t kSchemaCoordinateAtomicCasRequestV1 = 7107;
constexpr std::uint32_t kSchemaCoordinateAtomicCasResultV1 = 7108;
constexpr std::uint32_t kSchemaCoordinateAtomicRmwRequestV1 = 7109;
constexpr std::uint32_t kSchemaCoordinateAtomicRmwResultV1 = 7110;
constexpr std::uint32_t kSchemaCoordinateAdvisoryLockRequestV1 = 7111;
constexpr std::uint32_t kSchemaCoordinateAdvisoryLockResultV1 = 7112;
constexpr std::uint32_t kSchemaCoordinateAdvisoryLockReleaseRequestV1 = 7113;
constexpr std::uint32_t kSchemaCoordinateAdvisoryLockReleaseResultV1 = 7114;
constexpr std::uint32_t kSchemaCoordinateFunctionCallRequestV1 = 7115;
constexpr std::uint32_t kSchemaCoordinateFunctionCallResultV1 = 7116;
constexpr std::uint32_t kSchemaCoordinateOperatorCallRequestV1 = 7117;
constexpr std::uint32_t kSchemaCoordinateOperatorCallResultV1 = 7118;
constexpr std::uint32_t kSchemaCoordinateCastRequestV1 = 7119;
constexpr std::uint32_t kSchemaCoordinateCastResultV1 = 7120;
constexpr std::uint32_t kSchemaCoordinateCompareRequestV1 = 7121;
constexpr std::uint32_t kSchemaCoordinateCompareResultV1 = 7122;
constexpr std::uint32_t kSchemaCoordinateDomainOperationRequestV1 = 7123;
constexpr std::uint32_t kSchemaCoordinateDomainOperationResultV1 = 7124;
constexpr std::uint32_t kSchemaCoordinateUdrInvokeRequestV1 = 7125;
constexpr std::uint32_t kSchemaCoordinateUdrInvokeResultV1 = 7126;
constexpr std::uint32_t kSchemaCoordinateProcedureInvokeRequestV1 = 7127;
constexpr std::uint32_t kSchemaCoordinateProcedureInvokeResultV1 = 7128;
constexpr std::uint32_t kSchemaCoordinateFunctionInvokeRequestV1 = 7129;
constexpr std::uint32_t kSchemaCoordinateFunctionInvokeResultV1 = 7130;
constexpr std::uint32_t kSchemaCoordinateAggregateInvokeRequestV1 = 7131;
constexpr std::uint32_t kSchemaCoordinateAggregateInvokeResultV1 = 7132;
constexpr std::uint32_t kSchemaCoordinateSequenceNextvalRequestV1 = 7133;
constexpr std::uint32_t kSchemaCoordinateSequenceNextvalResultV1 = 7134;
constexpr std::uint32_t kSchemaCoordinateSequenceCurrvalRequestV1 = 7135;
constexpr std::uint32_t kSchemaCoordinateSequenceCurrvalResultV1 = 7136;
constexpr std::uint32_t kSchemaCoordinateSequenceSetvalRequestV1 = 7137;
constexpr std::uint32_t kSchemaCoordinateSequenceSetvalResultV1 = 7138;
constexpr std::uint32_t kSchemaCoordinateQueryNumericRequestV1 = 7139;
constexpr std::uint32_t kSchemaCoordinateQueryNumericResultV1 = 7140;
constexpr std::uint32_t kSchemaCoordinateAdvancedDatatypeFamilyRequestV1 = 7141;
constexpr std::uint32_t kSchemaCoordinateAdvancedDatatypeFamilyResultV1 = 7142;
constexpr std::uint32_t kSchemaCoordinateProjectRequestV1 = 7143;
constexpr std::uint32_t kSchemaCoordinateProjectResultV1 = 7144;
constexpr std::uint32_t kSchemaCoordinateCatalogIntrospectRequestV1 = 7263;
constexpr std::uint32_t kSchemaCoordinateCatalogIntrospectResultV1 = 7264;
constexpr std::uint32_t kSchemaCoordinateKvStructuredReadRequestV1 = 7157;
constexpr std::uint32_t kSchemaCoordinateKvStructuredReadResultV1 = 7158;
constexpr std::uint32_t kSchemaCoordinateKvStructuredMutateRequestV1 = 7159;
constexpr std::uint32_t kSchemaCoordinateKvStructuredMutateResultV1 = 7160;
constexpr std::uint32_t kSchemaCoordinateKvStructuredScanRequestV1 = 7161;
constexpr std::uint32_t kSchemaCoordinateKvStructuredScanResultV1 = 7162;
constexpr std::uint32_t kSchemaCoordinateKvStructuredStreamReadRequestV1 = 7163;
constexpr std::uint32_t kSchemaCoordinateKvStructuredStreamReadResultV1 = 7164;
constexpr std::uint32_t kSchemaCoordinateKvStructuredStreamAppendRequestV1 = 7165;
constexpr std::uint32_t kSchemaCoordinateKvStructuredStreamAppendResultV1 = 7166;
constexpr std::uint32_t kSchemaCoordinateKvStructuredTimeseriesRequestV1 = 7167;
constexpr std::uint32_t kSchemaCoordinateKvStructuredTimeseriesResultV1 = 7168;
constexpr std::uint32_t kSchemaCoordinateSystemConfigSetRequestV1 = 7169;
constexpr std::uint32_t kSchemaCoordinateSystemConfigSetResultV1 = 7170;
constexpr std::uint32_t kSchemaCoordinateDdlCreateDomainRequestV1 = 7171;
constexpr std::uint32_t kSchemaCoordinateDdlCreateDomainResultV1 = 7172;
constexpr std::uint32_t kSchemaCoordinateDdlCreateSchemaRequestV1 = 7173;
constexpr std::uint32_t kSchemaCoordinateDdlCreateSchemaResultV1 = 7174;
constexpr std::uint32_t kSchemaCoordinateDdlCreateTableRequestV1 = 7175;
constexpr std::uint32_t kSchemaCoordinateDdlCreateTableResultV1 = 7176;
constexpr std::uint32_t kSchemaCoordinateDdlCreateIndexRequestV1 = 7177;
constexpr std::uint32_t kSchemaCoordinateDdlCreateIndexResultV1 = 7178;
constexpr std::uint32_t kSchemaCoordinateDdlDropIndexRequestV1 = 7179;
constexpr std::uint32_t kSchemaCoordinateDdlDropIndexResultV1 = 7180;
constexpr std::uint32_t kSchemaCoordinateDdlAlterDomainRequestV1 = 7181;
constexpr std::uint32_t kSchemaCoordinateDdlAlterDomainResultV1 = 7182;
constexpr std::uint32_t kSchemaCoordinateDdlCreateViewRequestV1 = 7183;
constexpr std::uint32_t kSchemaCoordinateDdlCreateViewResultV1 = 7184;
constexpr std::uint32_t kSchemaCoordinateDdlCreatePublicationRequestV1 = 7551;
constexpr std::uint32_t kSchemaCoordinateDdlCreatePublicationResultV1 = 7552;
constexpr std::uint32_t kSchemaCoordinateDdlAlterPublicationRequestV1 = 7553;
constexpr std::uint32_t kSchemaCoordinateDdlAlterPublicationResultV1 = 7554;
constexpr std::uint32_t kSchemaCoordinateDdlDropPublicationRequestV1 = 7555;
constexpr std::uint32_t kSchemaCoordinateDdlDropPublicationResultV1 = 7556;
constexpr std::uint32_t kSchemaCoordinateDdlCreateSubscriptionRequestV1 = 7557;
constexpr std::uint32_t kSchemaCoordinateDdlCreateSubscriptionResultV1 = 7558;
constexpr std::uint32_t kSchemaCoordinateDdlAlterSubscriptionRequestV1 = 7559;
constexpr std::uint32_t kSchemaCoordinateDdlAlterSubscriptionResultV1 = 7560;
constexpr std::uint32_t kSchemaCoordinateDdlDropSubscriptionRequestV1 = 7561;
constexpr std::uint32_t kSchemaCoordinateDdlDropSubscriptionResultV1 = 7562;
constexpr std::uint32_t kSchemaCoordinateDdlCreateOperatorRequestV1 = 7563;
constexpr std::uint32_t kSchemaCoordinateDdlCreateOperatorResultV1 = 7564;
constexpr std::uint32_t kSchemaCoordinateDdlDropOperatorRequestV1 = 7565;
constexpr std::uint32_t kSchemaCoordinateDdlDropOperatorResultV1 = 7566;
constexpr std::uint32_t kSchemaCoordinateDdlCreateOperatorClassRequestV1 = 7567;
constexpr std::uint32_t kSchemaCoordinateDdlCreateOperatorClassResultV1 = 7568;
constexpr std::uint32_t kSchemaCoordinateDdlDropOperatorClassRequestV1 = 7569;
constexpr std::uint32_t kSchemaCoordinateDdlDropOperatorClassResultV1 = 7570;
constexpr std::uint32_t kSchemaCoordinateDdlCreateOperatorFamilyRequestV1 = 7571;
constexpr std::uint32_t kSchemaCoordinateDdlCreateOperatorFamilyResultV1 = 7572;
constexpr std::uint32_t kSchemaCoordinateDdlAlterOperatorFamilyRequestV1 = 7573;
constexpr std::uint32_t kSchemaCoordinateDdlAlterOperatorFamilyResultV1 = 7574;
constexpr std::uint32_t kSchemaCoordinateDdlDropOperatorFamilyRequestV1 = 7575;
constexpr std::uint32_t kSchemaCoordinateDdlDropOperatorFamilyResultV1 = 7576;
constexpr std::uint32_t kSchemaCoordinateDdlCreateExtensionRequestV1 = 7587;
constexpr std::uint32_t kSchemaCoordinateDdlCreateExtensionResultV1 = 7588;
constexpr std::uint32_t kSchemaCoordinateDdlAlterExtensionRequestV1 = 7589;
constexpr std::uint32_t kSchemaCoordinateDdlAlterExtensionResultV1 = 7590;
constexpr std::uint32_t kSchemaCoordinateDdlDropExtensionRequestV1 = 7591;
constexpr std::uint32_t kSchemaCoordinateDdlDropExtensionResultV1 = 7592;
constexpr std::uint32_t kSchemaCoordinateClusterCreatePlacementPolicyRequestV1 = 7599;
constexpr std::uint32_t kSchemaCoordinateClusterCreatePlacementPolicyResultV1 = 7600;
constexpr std::uint32_t kSchemaCoordinateClusterAlterPlacementPolicyRequestV1 = 7601;
constexpr std::uint32_t kSchemaCoordinateClusterAlterPlacementPolicyResultV1 = 7602;
constexpr std::uint32_t kSchemaCoordinateClusterDropPlacementPolicyRequestV1 = 7603;
constexpr std::uint32_t kSchemaCoordinateClusterDropPlacementPolicyResultV1 = 7604;
constexpr std::uint32_t kSchemaCoordinateVersionedBranchCreateRequestV1 = 7621;
constexpr std::uint32_t kSchemaCoordinateVersionedBranchCreateResultV1 = 7622;
constexpr std::uint32_t kSchemaCoordinateVersionedBranchDeleteRequestV1 = 7623;
constexpr std::uint32_t kSchemaCoordinateVersionedBranchDeleteResultV1 = 7624;
constexpr std::uint32_t kSchemaCoordinateVersionedDiffRequestV1 = 7625;
constexpr std::uint32_t kSchemaCoordinateVersionedDiffResultV1 = 7626;
constexpr std::uint32_t kSchemaCoordinateVersionedTagRequestV1 = 7627;
constexpr std::uint32_t kSchemaCoordinateVersionedTagResultV1 = 7628;
constexpr std::uint32_t kSchemaCoordinateVersionedRevertRequestV1 = 7629;
constexpr std::uint32_t kSchemaCoordinateVersionedRevertResultV1 = 7630;
constexpr std::uint32_t kSchemaCoordinateVersionedResetRequestV1 = 7631;
constexpr std::uint32_t kSchemaCoordinateVersionedResetResultV1 = 7632;
constexpr std::uint32_t kSchemaCoordinateBitemporalAsOfRequestV1 = 7675;
constexpr std::uint32_t kSchemaCoordinateBitemporalAsOfResultV1 = 7676;
constexpr std::uint32_t kSchemaCoordinateVerifiableHistoryProveRequestV1 = 7667;
constexpr std::uint32_t kSchemaCoordinateVerifiableHistoryProveResultV1 = 7668;
constexpr std::uint32_t kSchemaCoordinateVerifyProofDescriptorRequestV1 = 7677;
constexpr std::uint32_t kSchemaCoordinateVerifyProofDescriptorResultV1 = 7678;
constexpr std::uint32_t kSchemaCoordinateVersionedMergeRequestV1 = 7669;
constexpr std::uint32_t kSchemaCoordinateVersionedMergeResultV1 = 7670;
constexpr std::uint32_t kSchemaCoordinateVersionedHashReadRequestV1 = 7671;
constexpr std::uint32_t kSchemaCoordinateVersionedHashReadResultV1 = 7672;
constexpr std::uint32_t kSchemaCoordinateVersionedStatusReadRequestV1 = 7673;
constexpr std::uint32_t kSchemaCoordinateVersionedStatusReadResultV1 = 7674;
constexpr std::uint32_t kSchemaCoordinateAccelLlvmPolicySetRequestV1 = 7633;
constexpr std::uint32_t kSchemaCoordinateAccelLlvmPolicySetResultV1 = 7634;
constexpr std::uint32_t kSchemaCoordinateAccelLlvmCompileRequestV1 = 7635;
constexpr std::uint32_t kSchemaCoordinateAccelLlvmCompileResultV1 = 7636;
constexpr std::uint32_t kSchemaCoordinateAccelLlvmInspectRequestV1 = 7637;
constexpr std::uint32_t kSchemaCoordinateAccelLlvmInspectResultV1 = 7638;
constexpr std::uint32_t kSchemaCoordinateDdlDropCastRequestV1 = 7579;
constexpr std::uint32_t kSchemaCoordinateDdlDropCastResultV1 = 7580;
constexpr std::uint32_t kSchemaCoordinateDdlCreateMaterializedViewRequestV1 = 7303;
constexpr std::uint32_t kSchemaCoordinateDdlCreateMaterializedViewResultV1 = 7304;
constexpr std::uint32_t kSchemaCoordinateDdlAlterViewRequestV1 = 7185;
constexpr std::uint32_t kSchemaCoordinateDdlAlterViewResultV1 = 7186;
constexpr std::uint32_t kSchemaCoordinateDdlDropViewRequestV1 = 7187;
constexpr std::uint32_t kSchemaCoordinateDdlDropViewResultV1 = 7188;
constexpr std::uint32_t kSchemaCoordinateDdlRefreshMaterializedViewRequestV1 = 7289;
constexpr std::uint32_t kSchemaCoordinateDdlRefreshMaterializedViewResultV1 = 7290;
constexpr std::uint32_t kSchemaCoordinateDdlDropMaterializedViewRequestV1 = 7297;
constexpr std::uint32_t kSchemaCoordinateDdlDropMaterializedViewResultV1 = 7298;
constexpr std::uint32_t kSchemaCoordinateDdlCreateTypeRequestV1 = 7291;
constexpr std::uint32_t kSchemaCoordinateDdlCreateTypeResultV1 = 7292;
constexpr std::uint32_t kSchemaCoordinateDdlCreateTableAsQueryWithDataRequestV1 = 7331;
constexpr std::uint32_t kSchemaCoordinateDdlCreateTableAsQueryWithDataResultV1 = 7332;
constexpr std::uint32_t kSchemaCoordinateDdlCreateTableAsQueryWithNoDataRequestV1 = 7333;
constexpr std::uint32_t kSchemaCoordinateDdlCreateTableAsQueryWithNoDataResultV1 = 7334;
constexpr std::uint32_t kSchemaCoordinateDdlDropTableRequestV1 = 7335;
constexpr std::uint32_t kSchemaCoordinateDdlDropTableResultV1 = 7336;
constexpr std::uint32_t kSchemaCoordinateDdlAlterTypeRequestV1 = 7293;
constexpr std::uint32_t kSchemaCoordinateDdlAlterTypeResultV1 = 7294;
constexpr std::uint32_t kSchemaCoordinateDdlDropTypeRequestV1 = 7295;
constexpr std::uint32_t kSchemaCoordinateDdlDropTypeResultV1 = 7296;
constexpr std::uint32_t kSchemaCoordinateDdlCreateTriggerRequestV1 = 7189;
constexpr std::uint32_t kSchemaCoordinateDdlCreateTriggerResultV1 = 7190;
constexpr std::uint32_t kSchemaCoordinateDdlAlterTriggerRequestV1 = 7191;
constexpr std::uint32_t kSchemaCoordinateDdlAlterTriggerResultV1 = 7192;
constexpr std::uint32_t kSchemaCoordinateDdlDropTriggerRequestV1 = 7193;
constexpr std::uint32_t kSchemaCoordinateDdlDropTriggerResultV1 = 7194;
constexpr std::uint32_t kSchemaCoordinateDdlCreateProcedureRequestV1 = 7195;
constexpr std::uint32_t kSchemaCoordinateDdlCreateProcedureResultV1 = 7196;
constexpr std::uint32_t kSchemaCoordinateDdlAlterProcedureRequestV1 = 7197;
constexpr std::uint32_t kSchemaCoordinateDdlAlterProcedureResultV1 = 7198;
constexpr std::uint32_t kSchemaCoordinateDdlDropProcedureRequestV1 = 7199;
constexpr std::uint32_t kSchemaCoordinateDdlDropProcedureResultV1 = 7200;
constexpr std::uint32_t kSchemaCoordinateDdlCreateFunctionRequestV1 = 7201;
constexpr std::uint32_t kSchemaCoordinateDdlCreateFunctionResultV1 = 7202;
constexpr std::uint32_t kSchemaCoordinateDdlAlterFunctionRequestV1 = 7203;
constexpr std::uint32_t kSchemaCoordinateDdlAlterFunctionResultV1 = 7204;
constexpr std::uint32_t kSchemaCoordinateDdlDropFunctionRequestV1 = 7205;
constexpr std::uint32_t kSchemaCoordinateDdlDropFunctionResultV1 = 7206;
constexpr std::uint32_t kSchemaCoordinateDdlCreatePackageRequestV1 = 7207;
constexpr std::uint32_t kSchemaCoordinateDdlCreatePackageResultV1 = 7208;
constexpr std::uint32_t kSchemaCoordinateDdlCreateSynonymRequestV1 = 7187;
constexpr std::uint32_t kSchemaCoordinateDdlCreateSynonymResultV1 = 7188;
constexpr std::uint32_t kSchemaCoordinateDdlCreateForeignTableRequestV1 = 7315;
constexpr std::uint32_t kSchemaCoordinateDdlCreateForeignTableResultV1 = 7316;
constexpr std::uint32_t kSchemaCoordinateDdlCreateFdwRequestV1 = 7319;
constexpr std::uint32_t kSchemaCoordinateDdlCreateFdwResultV1 = 7320;
constexpr std::uint32_t kSchemaCoordinateDdlDropFdwRequestV1 = 7321;
constexpr std::uint32_t kSchemaCoordinateDdlDropFdwResultV1 = 7322;
constexpr std::uint32_t kSchemaCoordinateDdlDropForeignTableRequestV1 = 7317;
constexpr std::uint32_t kSchemaCoordinateDdlDropForeignTableResultV1 = 7318;
constexpr std::uint32_t kSchemaCoordinateDdlDropSynonymRequestV1 = 7313;
constexpr std::uint32_t kSchemaCoordinateDdlDropSynonymResultV1 = 7314;
constexpr std::uint32_t kSchemaCoordinateDdlDropPackageRequestV1 = 7299;
constexpr std::uint32_t kSchemaCoordinateDdlDropPackageResultV1 = 7300;
constexpr std::uint32_t kSchemaCoordinateDdlAlterPackageRequestV1 = 7301;
constexpr std::uint32_t kSchemaCoordinateDdlAlterPackageResultV1 = 7302;
constexpr std::uint32_t kSchemaCoordinateDdlAlterSequenceRequestV1 = 7305;
constexpr std::uint32_t kSchemaCoordinateDdlAlterSequenceResultV1 = 7306;
constexpr std::uint32_t kSchemaCoordinateDdlDropSequenceRequestV1 = 7307;
constexpr std::uint32_t kSchemaCoordinateDdlDropSequenceResultV1 = 7308;
constexpr std::uint32_t kSchemaCoordinateDdlCreateTemporaryTableRequestV1 = 7209;
constexpr std::uint32_t kSchemaCoordinateDdlCreateTemporaryTableResultV1 = 7210;
constexpr std::uint32_t kSchemaCoordinateDdlDropTemporaryTableRequestV1 = 7211;
constexpr std::uint32_t kSchemaCoordinateDdlDropTemporaryTableResultV1 = 7212;
constexpr std::uint32_t kSchemaCoordinateDdlCreateOrReplaceSrsRequestV1 = 7215;
constexpr std::uint32_t kSchemaCoordinateDdlDropSrsRequestV1 = 7217;
constexpr std::uint32_t kSchemaCoordinateDdlCreateOrReplaceSrsResultV1 = 7216;
constexpr std::uint32_t kSchemaCoordinateDdlDropSrsResultV1 = 7218;
constexpr std::uint32_t kSchemaCoordinateDdlCreateRewriteRuleRequestV1 = 7219;
constexpr std::uint32_t kSchemaCoordinateDdlCreateRewriteRuleResultV1 = 7220;
constexpr std::uint32_t kSchemaCoordinateDdlAlterRewriteRuleRequestV1 = 7221;
constexpr std::uint32_t kSchemaCoordinateDdlAlterRewriteRuleResultV1 = 7222;
constexpr std::uint32_t kSchemaCoordinateDdlDropRewriteRuleRequestV1 = 7223;
constexpr std::uint32_t kSchemaCoordinateDdlDropRewriteRuleResultV1 = 7224;
constexpr std::uint32_t kSchemaCoordinateDdlValidateConstraintRequestV1 = 7225;
constexpr std::uint32_t kSchemaCoordinateDdlValidateConstraintResultV1 = 7226;
constexpr std::uint32_t kSchemaCoordinateSecurityCreatePrivilegeTemplateRequestV1 = 7227;
constexpr std::uint32_t kSchemaCoordinateSecurityCreatePrivilegeTemplateResultV1 = 7228;
constexpr std::uint32_t kSchemaCoordinateSecurityCreateUserRequestV1 = 7323;
constexpr std::uint32_t kSchemaCoordinateSecurityCreateUserResultV1 = 7324;
constexpr std::uint32_t kSchemaCoordinateSecurityAlterUserRequestV1 = 7353;
constexpr std::uint32_t kSchemaCoordinateSecurityAlterUserResultV1 = 7354;
constexpr std::uint32_t kSchemaCoordinateSecurityCreateRoleRequestV1 = 7355;
constexpr std::uint32_t kSchemaCoordinateSecurityCreateRoleResultV1 = 7356;
constexpr std::uint32_t kSchemaCoordinateSecurityCreatePolicyRequestV1 = 7359;
constexpr std::uint32_t kSchemaCoordinateSecurityCreatePolicyResultV1 = 7360;
constexpr std::uint32_t kSchemaCoordinateSecurityDropPolicyRequestV1 = 7361;
constexpr std::uint32_t kSchemaCoordinateSecurityDropPolicyResultV1 = 7362;
constexpr std::uint32_t kSchemaCoordinateSecurityAlterRoleRequestV1 = 7363;
constexpr std::uint32_t kSchemaCoordinateSecurityAlterRoleResultV1 = 7364;
constexpr std::uint32_t kSchemaCoordinateSecurityDropRoleRequestV1 = 7357;
constexpr std::uint32_t kSchemaCoordinateSecurityDropRoleResultV1 = 7358;
constexpr std::uint32_t kSchemaCoordinateSecurityAlterPrivilegeTemplateRequestV1 = 7229;
constexpr std::uint32_t kSchemaCoordinateSecurityAlterPrivilegeTemplateResultV1 = 7230;
constexpr std::uint32_t kSchemaCoordinateSecurityDropPrivilegeTemplateRequestV1 = 7231;
constexpr std::uint32_t kSchemaCoordinateSecurityDropPrivilegeTemplateResultV1 = 7232;
constexpr std::uint32_t kSchemaCoordinateDatabaseCreateTemplateCloneRequestV1 = 7233;
constexpr std::uint32_t kSchemaCoordinateDatabaseCreateTemplateCloneResultV1 = 7234;
constexpr std::uint32_t kSchemaCoordinateDdlCreateAggregateRequestV1 = 7235;
constexpr std::uint32_t kSchemaCoordinateDdlCreateAggregateResultV1 = 7236;
constexpr std::uint32_t kSchemaCoordinateDdlAlterAggregateRequestV1 = 7237;
constexpr std::uint32_t kSchemaCoordinateDdlAlterAggregateResultV1 = 7238;
constexpr std::uint32_t kSchemaCoordinateDdlDropAggregateRequestV1 = 7239;
constexpr std::uint32_t kSchemaCoordinateDdlDropAggregateResultV1 = 7240;
constexpr std::uint32_t kSchemaCoordinateDdlPurgeSystemHistoryRequestV1 = 7241;
constexpr std::uint32_t kSchemaCoordinateDdlPurgeSystemHistoryResultV1 = 7242;
constexpr std::uint32_t kSchemaCoordinateDdlSetIndexOptimizerEligibilityRequestV1 = 7243;
constexpr std::uint32_t kSchemaCoordinateDdlSetIndexOptimizerEligibilityResultV1 = 7244;
constexpr std::uint32_t kSchemaCoordinateDdlSetTableTypeEnforcementRequestV1 = 7245;
constexpr std::uint32_t kSchemaCoordinateDdlSetTableTypeEnforcementResultV1 = 7246;
constexpr std::uint32_t kSchemaCoordinateDatabaseSerializeLogicalSnapshotRequestV1 = 7247;
constexpr std::uint32_t kSchemaCoordinateDatabaseSerializeLogicalSnapshotResultV1 = 7248;
constexpr std::uint32_t kSchemaCoordinateDatabaseDeserializeLogicalSnapshotRequestV1 = 7249;
constexpr std::uint32_t kSchemaCoordinateDatabaseDeserializeLogicalSnapshotResultV1 = 7250;
constexpr std::uint32_t kSchemaCoordinateDdlCreateMacroRequestV1 = 7251;
constexpr std::uint32_t kSchemaCoordinateDdlCreateMacroResultV1 = 7252;
constexpr std::uint32_t kSchemaCoordinateDdlCreateDictionaryRequestV1 = 7259;
constexpr std::uint32_t kSchemaCoordinateDdlCreateDictionaryResultV1 = 7260;
constexpr std::uint32_t kSchemaCoordinateDdlDropDictionaryRequestV1 = 7261;
constexpr std::uint32_t kSchemaCoordinateDdlDropDictionaryResultV1 = 7262;
constexpr std::uint32_t kSchemaCoordinateDdlAlterDictionaryRequestV1 = 7265;
constexpr std::uint32_t kSchemaCoordinateDdlAlterDictionaryResultV1 = 7266;
constexpr std::uint32_t kSchemaCoordinateDdlCreateContinuousViewRequestV1 = 7267;
constexpr std::uint32_t kSchemaCoordinateDdlCreateContinuousViewResultV1 = 7268;
constexpr std::uint32_t kSchemaCoordinateDdlAlterContinuousViewRequestV1 = 7269;
constexpr std::uint32_t kSchemaCoordinateDdlAlterContinuousViewResultV1 = 7270;
constexpr std::uint32_t kSchemaCoordinateDdlDropContinuousViewRequestV1 = 7271;
constexpr std::uint32_t kSchemaCoordinateDdlDropContinuousViewResultV1 = 7272;
constexpr std::uint32_t kSchemaCoordinateDmlAsyncInsertSubmitRequestV1 = 7273;
constexpr std::uint32_t kSchemaCoordinateDmlAsyncInsertSubmitResultV1 = 7274;
constexpr std::uint32_t kSchemaCoordinateDmlAsyncInsertStatusRequestV1 = 7275;
constexpr std::uint32_t kSchemaCoordinateDmlAsyncInsertStatusResultV1 = 7276;
constexpr std::uint32_t kSchemaCoordinateDmlAsyncInsertCancelRequestV1 = 7277;
constexpr std::uint32_t kSchemaCoordinateDmlAsyncInsertCancelResultV1 = 7278;
constexpr std::uint32_t kSchemaCoordinateDmlCounterAddRequestV1 = 7281;
constexpr std::uint32_t kSchemaCoordinateDmlCounterAddResultV1 = 7282;
constexpr std::uint32_t kSchemaCoordinateDmlConditionalMutateRequestV1 = 7279;
constexpr std::uint32_t kSchemaCoordinateDmlConditionalMutateResultV1 = 7280;
constexpr std::uint32_t kSchemaCoordinateDmlTimeseriesSchemaWriteRequestV1 = 7283;
constexpr std::uint32_t kSchemaCoordinateDmlTimeseriesSchemaWriteResultV1 = 7284;
constexpr std::uint32_t kSchemaCoordinateDdlTimeseriesSeriesCardinalityPolicyRequestV1 = 7285;
constexpr std::uint32_t kSchemaCoordinateDdlTimeseriesSeriesCardinalityPolicyResultV1 = 7286;
constexpr std::uint32_t kSchemaCoordinateDdlCreateTimeseriesValueCacheRequestV1 = 7287;
constexpr std::uint32_t kSchemaCoordinateDdlCreateTimeseriesValueCacheResultV1 = 7288;
constexpr std::uint32_t kSchemaCoordinateDdlAlterTimeseriesValueCacheRequestV1 = 7289;
constexpr std::uint32_t kSchemaCoordinateDdlAlterTimeseriesValueCacheResultV1 = 7290;
constexpr std::uint32_t kSchemaCoordinateDdlDropTimeseriesValueCacheRequestV1 = 7291;
constexpr std::uint32_t kSchemaCoordinateDdlDropTimeseriesValueCacheResultV1 = 7292;
constexpr std::uint32_t kSchemaCoordinateDdlDropMacroRequestV1 = 7253;
constexpr std::uint32_t kSchemaCoordinateDdlDropMacroResultV1 = 7254;
constexpr std::uint32_t kSchemaCoordinateAdminRegisterExternalRelationResolverRequestV1 = 7255;
constexpr std::uint32_t kSchemaCoordinateAdminRegisterExternalRelationResolverResultV1 = 7256;
constexpr std::uint32_t kSchemaCoordinateAdminUnregisterExternalRelationResolverRequestV1 = 7257;
constexpr std::uint32_t kSchemaCoordinateAdminUnregisterExternalRelationResolverResultV1 = 7258;
constexpr std::uint32_t kSchemaCoordinateDdlRenameObjectVectorRequestV1 = 7213;
constexpr std::uint32_t kSchemaCoordinateDdlRenameObjectVectorResultV1 = 7214;
constexpr std::uint32_t kSchemaCoordinateDdlRenameObjectRequestV1 = 7679;
constexpr std::uint32_t kSchemaCoordinateDdlRenameObjectResultV1 = 7680;
constexpr std::uint32_t kSchemaCoordinateAggregateRequestV1 = 7145;
constexpr std::uint32_t kSchemaCoordinateAggregateResultV1 = 7146;
constexpr std::uint32_t kSchemaCoordinateGroupRequestV1 = 7147;
constexpr std::uint32_t kSchemaCoordinateGroupResultV1 = 7148;
constexpr std::uint32_t kSchemaCoordinateSecurityCreateGroupMappingRequestV1 = 7365;
constexpr std::uint32_t kSchemaCoordinateSecurityCreateGroupMappingResultV1 = 7366;
constexpr std::uint32_t kSchemaCoordinateSecurityDropGroupMappingRequestV1 = 7367;
constexpr std::uint32_t kSchemaCoordinateSecurityDropGroupMappingResultV1 = 7368;
constexpr std::uint32_t kSchemaCoordinateSecurityGrantRequestV1 = 7369;
constexpr std::uint32_t kSchemaCoordinateSecurityGrantResultV1 = 7370;
constexpr std::uint32_t kSchemaCoordinateSecurityRevokeRequestV1 = 7371;
constexpr std::uint32_t kSchemaCoordinateSecurityRevokeResultV1 = 7372;
constexpr std::uint32_t kSchemaCoordinateSecurityAlterPolicyRequestV1 = 7373;
constexpr std::uint32_t kSchemaCoordinateSecurityAlterPolicyResultV1 = 7374;
constexpr std::uint32_t kSchemaCoordinateSecurityDropUserRequestV1 = 7375;
constexpr std::uint32_t kSchemaCoordinateSecurityDropUserResultV1 = 7376;
constexpr std::uint32_t kSchemaCoordinateSecurityAuthenticateRequestV1 = 7377;
constexpr std::uint32_t kSchemaCoordinateSecurityAuthenticateResultV1 = 7378;
constexpr std::uint32_t kSchemaCoordinateSecurityDeauthenticateRequestV1 = 7379;
constexpr std::uint32_t kSchemaCoordinateSecurityDeauthenticateResultV1 = 7380;
constexpr std::uint32_t kSchemaSessionRoleSwitchRequestV1 = 7381;
constexpr std::uint32_t kSchemaSessionRoleSwitchResultV1 = 7382;
constexpr std::uint32_t kSchemaSessionSettingSetRequestV1 = 7383;
constexpr std::uint32_t kSchemaSessionSettingSetResultV1 = 7384;
constexpr std::uint32_t kSchemaSessionSettingResetRequestV1 = 7385;
constexpr std::uint32_t kSchemaSessionSettingResetResultV1 = 7386;
constexpr std::uint32_t kSchemaSessionSettingGetRequestV1 = 7387;
constexpr std::uint32_t kSchemaSessionSettingGetResultV1 = 7388;
constexpr std::uint32_t kSchemaSessionDefaultQualifierSetRequestV1 = 7389;
constexpr std::uint32_t kSchemaSessionDefaultQualifierSetResultV1 = 7390;
constexpr std::uint32_t kSchemaSessionDiscardRequestV1 = 7391;
constexpr std::uint32_t kSchemaSessionDiscardResultV1 = 7392;
constexpr std::uint32_t kSchemaSessionSnapshotHandleRequestV1 = 7393;
constexpr std::uint32_t kSchemaSessionSnapshotHandleResultV1 = 7394;
constexpr std::uint32_t kSchemaContextSetRequestV1 = 7395;
constexpr std::uint32_t kSchemaContextSetResultV1 = 7396;
constexpr std::uint32_t kSchemaContextUnsetRequestV1 = 7397;
constexpr std::uint32_t kSchemaContextUnsetResultV1 = 7398;
constexpr std::uint32_t kSchemaContextGetRequestV1 = 7399;
constexpr std::uint32_t kSchemaContextGetResultV1 = 7400;
constexpr std::uint32_t kSchemaStmtPrepareRequestV1 = 7401;
constexpr std::uint32_t kSchemaStmtPrepareResultV1 = 7402;
constexpr std::uint32_t kSchemaStmtExecuteDirectRequestV1 = 7403;
constexpr std::uint32_t kSchemaStmtExecuteDirectResultV1 = 7404;
constexpr std::uint32_t kSchemaStmtFreeRequestV1 = 7405;
constexpr std::uint32_t kSchemaStmtFreeResultV1 = 7406;
constexpr std::uint32_t kSchemaStmtCancelRequestV1 = 7407;
constexpr std::uint32_t kSchemaStmtCancelResultV1 = 7408;
constexpr std::uint32_t kSchemaParameterBindRequestV1 = 7409;
constexpr std::uint32_t kSchemaParameterBindResultV1 = 7410;
constexpr std::uint32_t kSchemaResultPageRequestV1 = 7411;
constexpr std::uint32_t kSchemaResultPageResultV1 = 7412;
constexpr std::uint32_t kSchemaQueryExplainRequestV1 = 7415;
constexpr std::uint32_t kSchemaQueryExplainResultV1 = 7416;
constexpr std::uint32_t kSchemaCoordinateDmlUpdateRowsBindRequestV1 = 7721;
constexpr std::uint32_t kSchemaCoordinateDmlUpdateRowsBindResultV1 = 7722;
// Private authenticated IPRQ carrier: a fixed 120-byte semantic header plus
// zero or more 24-byte generation-free mapping demands. The success result is
// exactly one engine-issued 24-byte import_rows_plan_descriptor reference.
constexpr std::uint32_t kSchemaCoordinateDmlPlanImportRowsBindRequestV1 =
    7723;
constexpr std::uint32_t kSchemaCoordinateDmlPlanImportRowsBindResultV1 =
    7724;
// Private authenticated statement-management binding.  These messages bind
// syntax-only statement names and an already canonical nested body to the
// live engine receipt before the manifest-listed SBPQ/SBPD or SBFQ/SBFD
// coordination pairs are used.
constexpr std::uint32_t kSchemaStmtPrepareBindRequestV1 = 7725;
constexpr std::uint32_t kSchemaStmtPrepareBindResultV1 = 7726;
constexpr std::uint32_t kSchemaStmtFreeBindRequestV1 = 7727;
constexpr std::uint32_t kSchemaStmtFreeBindResultV1 = 7728;
constexpr std::uint32_t kSchemaStmtExecuteDirectBindRequestV1 = 7729;
constexpr std::uint32_t kSchemaStmtExecuteDirectBindResultV1 = 7730;
// Authenticated named prepared-statement execution. The request contains only
// the live receipt, exact statement name, and canonical parameter bytes; the
// success result is one engine-issued SBXD operand.
constexpr std::uint32_t kSchemaStmtExecuteRequestV1 = 7731;
constexpr std::uint32_t kSchemaStmtExecuteResultV1 = 7732;
constexpr std::uint32_t kSchemaStmtCancelBindRequestV1 = 7733;
constexpr std::uint32_t kSchemaStmtCancelBindResultV1 = 7734;
constexpr std::uint32_t kSchemaParameterBindPrivateRequestV1 = 7735;
constexpr std::uint32_t kSchemaParameterBindPrivateResultV1 = 7736;
constexpr std::uint32_t kSchemaQueryExplainBindRequestV1 = 7737;
constexpr std::uint32_t kSchemaQueryExplainBindResultV1 = 7738;
constexpr std::uint32_t kSchemaNameResolveBindRequestV1 = 7739;
constexpr std::uint32_t kSchemaNameResolveBindResultV1 = 7740;
constexpr std::uint32_t kSchemaOptimizerStatsReadRequestV1 = 7741;
constexpr std::uint32_t kSchemaOptimizerStatsReadResultV1 = 7742;
constexpr std::uint32_t kSchemaOptimizerStatsDropRequestV1 = 7743;
constexpr std::uint32_t kSchemaOptimizerStatsDropResultV1 = 7744;
constexpr std::uint32_t kSchemaNameResolveRequestV1 = 7417;
constexpr std::uint32_t kSchemaNameResolveResultV1 = 7418;
constexpr std::uint32_t kSchemaParseTextRequestV1 = 7419;
constexpr std::uint32_t kSchemaParseTextResultV1 = 7420;
constexpr std::uint32_t kSchemaCatalogEpochCheckRequestV1 = 7421;
constexpr std::uint32_t kSchemaCatalogEpochCheckResultV1 = 7422;
constexpr std::uint32_t kSchemaParseTextBindRequestV1 = 7745;
constexpr std::uint32_t kSchemaParseTextBindResultV1 = 7746;
constexpr std::uint32_t kSchemaCatalogEpochCheckBindRequestV1 = 7747;
constexpr std::uint32_t kSchemaCatalogEpochCheckBindResultV1 = 7748;
constexpr std::uint32_t kSchemaDatabaseAttachRequestV1 = 7423;
constexpr std::uint32_t kSchemaDatabaseAttachResultV1 = 7424;
constexpr std::uint32_t kSchemaDatabaseAttachBindRequestV1 = 7749;
constexpr std::uint32_t kSchemaDatabaseAttachBindResultV1 = 7750;
// Private statement-scoped source-artifact retention. The request carries one
// exact SARQ plus its canonical SAM1 bytes; the success response is one exact
// engine-issued SARA. Refusals use the correlated diagnostic pair.
constexpr std::uint32_t kSchemaSourceArtifactRetainRequestV1 = 7751;
constexpr std::uint32_t kSchemaSourceArtifactRetainResultV1 = 7752;
// Authenticated CREATE SCHEMA recovery. The request is one exact 1432-byte
// CSRQ (canonical CSQX plus literal CSDO); success is one exact 320-byte CSRS.
constexpr std::uint32_t kSchemaDdlCreateSchemaRecoveryRequestV1 = 7753;
constexpr std::uint32_t kSchemaDdlCreateSchemaRecoveryResultV1 = 7754;
constexpr std::uint32_t kSchemaSecurityAlterPolicyBindRequestV1 = 7755;
constexpr std::uint32_t kSchemaCoordinateDmlDeleteRowsBindRequestV1 = 7757;
constexpr std::uint32_t kSchemaCoordinateDmlDeleteRowsBindResultV1 = 7758;
// SB_CREATE_DETACHED_SBPS_WIRE (owner 2026-12-20): see create_database_detached_codec.hpp.
constexpr std::uint32_t kSchemaCreatePlanNamesRequestV1 = 7759;
constexpr std::uint32_t kSchemaCreatePlanNamesResultV1 = 7760;
constexpr std::uint32_t kSchemaCreateDatabaseDetachedRequestV1 = 7761;
constexpr std::uint32_t kSchemaCreateDatabaseDetachedResultV1 = 7762;
constexpr std::uint32_t kSchemaSecurityAlterPolicyBindResultV1 = 7756;
// Private raw-carrier narrow-query binding coordination.  These schemas are
// deliberately not TLV envelopes: 7707 is exactly one canonical SBQNDR01 and
// 7708 is success-only exactly one engine-issued SBQNPB01.
constexpr std::uint32_t kSchemaQueryNarrowBindingIssueRequestV1 = 7707;
constexpr std::uint32_t kSchemaQueryNarrowBindingIssueResultV1 = 7708;
// Private contextual-TEXT literal profile coordination. 7711 is exactly one
// canonical SBTLNR02 request and 7712 is success-only exactly one
// engine-issued SBTLNS02 result. Refusals use the correlated diagnostic pair.
constexpr std::uint32_t kSchemaContextualTextLiteralProfileIssueRequestV2 =
    7711;
constexpr std::uint32_t kSchemaContextualTextLiteralProfileIssueResultV2 =
    7712;
// Private bulk-import stream transport. These are independent SBPS messages;
// they are not PAYLOAD_CHUNK fragments.
constexpr std::uint32_t kSchemaBulkImportStreamChunkV1 = 7715;
constexpr std::uint32_t kSchemaBulkImportStreamChunkAckV1 = 7716;
constexpr std::uint32_t kSchemaBulkImportStreamSealV1 = 7717;
constexpr std::uint32_t kSchemaBulkImportStreamSealAckV1 = 7718;
constexpr std::uint32_t kSchemaBulkImportStreamBindV1 = 7719;
constexpr std::uint32_t kSchemaBulkImportStreamBindAckV1 = 7720;
constexpr std::uint32_t kSchemaCoordinateSortRequestV1 = 7149;
constexpr std::uint32_t kSchemaCoordinateSortResultV1 = 7150;
constexpr std::uint32_t kSchemaCoordinateLimitRequestV1 = 7151;
constexpr std::uint32_t kSchemaCoordinateLimitResultV1 = 7152;
constexpr std::uint32_t kSchemaCoordinateWindowRequestV1 = 7153;
constexpr std::uint32_t kSchemaCoordinateWindowResultV1 = 7154;
constexpr std::uint32_t kSchemaCoordinateReturnResultSetRequestV1 = 7155;
constexpr std::uint32_t kSchemaCoordinateReturnResultSetResultV1 = 7156;

constexpr std::uint8_t kCapabilityBaseline = 0x01u;
constexpr std::uint8_t kCapabilityTransactionRoutingV2 = 0x02u;
constexpr std::uint8_t kCapabilityPreparedMetadataTransferV1 = 0x04u;
constexpr std::uint8_t kCapabilityRelationDescriptorProjectionV3 = 0x08u;
constexpr std::uint8_t kKnownCapabilityByte0 =
    kCapabilityBaseline | kCapabilityTransactionRoutingV2 |
    kCapabilityPreparedMetadataTransferV1 |
    kCapabilityRelationDescriptorProjectionV3;
constexpr std::uint32_t kSchemaRenderUuidRequestV1 = 7003;
constexpr std::uint32_t kSchemaRenderUuidResultV1 = 7004;
constexpr std::uint32_t kSchemaEventSubscribeRequestV1 = 5001;
constexpr std::uint32_t kSchemaEventSubscribeResultV1 = 5002;
constexpr std::uint32_t kSchemaEventUnsubscribeRequestV1 = 5003;
constexpr std::uint32_t kSchemaEventUnsubscribeResultV1 = 5004;
constexpr std::uint32_t kSchemaEventNotificationV1 = 5005;
constexpr std::uint32_t kSchemaEventAckV1 = 5006;
constexpr std::uint32_t kSchemaEventBackpressureV1 = 5007;

enum class MessageType : std::uint16_t {
  kReserved = 0,
  kHello = 1,
  kHelloAccept = 2,
  kHelloReject = 3,
  kAuthHandoff = 10,
  kAuthResult = 11,
  kAuthChallenge = 12,
  kAttachDatabase = 20,
  kAttachResult = 21,
  kManagementRequest = 30,
  kManagementResult = 31,
  kResolveNameRequest = 32,
  kResolveNameResult = 33,
  kRenderUuidRequest = 34,
  kRenderUuidResult = 35,
  kAcquireStatementContextRequest = 36,
  kAcquireStatementContextResult = 37,
  kNegotiateLiteralDescriptorsRequest = 38,
  kNegotiateLiteralDescriptorsResult = 39,
  kPrepareSblr = 40,
  kPrepareResult = 41,
  kExecuteSblr = 42,
  kExecuteResult = 43,
  kFetch = 44,
  kFetchResult = 45,
  kCloseCursor = 46,
  kCloseCursorResult = 47,
  kClosePreparedSblr = 48,
  kClosePreparedSblrResult = 49,
  kBeginParameterExecutionCoordinationRequest = 50,
  kBeginParameterExecutionCoordinationResult = 51,
  kNegotiateVariableDescriptorsRequest = 52,
  kNegotiateVariableDescriptorsResult = 53,
  kFinalizeVariableBindingRequest = 54,
  kFinalizeVariableBindingResult = 55,
  kBeginVariableFrameRequest = 56,
  kBeginVariableFrameResult = 57,
  kCloseVariableFrameRequest = 58,
  kCloseVariableFrameResult = 59,
  kAssignVariableValuesRequest = 60,
  kAssignVariableValuesResult = 61,
  kIssueSourceMapRequest = 62,
  kIssueSourceMapResult = 63,
  kIssueErrorVectorRequest = 64,
  kIssueErrorVectorResult = 65,
  kReserveSavepointRequest = 66,
  kReserveSavepointResult = 67,
  kReserveAutonomousFrameRequest = 68,
  kReserveAutonomousFrameResult = 69,
  kCoordinateReservationReleaseRequest = 72,
  kCoordinateReservationReleaseResult = 73,
  kCoordinateTemporaryInstanceCleanupRequest = 76,
  kCoordinateTemporaryInstanceCleanupResult = 77,
  kCoordinateCursorOpenRequest = 78,
  kCoordinateCursorOpenResult = 79,
  kCoordinateReadByKeyRequest = 80,
  kCoordinateReadByKeyResult = 81,
  kCoordinateReadRangeRequest = 82,
  kCoordinateReadRangeResult = 83,
  kCoordinateReadStreamRequest = 84,
  kCoordinateReadStreamResult = 85,
  kCoordinateResultSetPassRequest = 86,
  kCoordinateResultSetPassResult = 87,
  kCoordinateAccessCursorOpenRequest = 88,
  kCoordinateAccessCursorOpenResult = 89,
  kCoordinateAccessCursorFetchRequest = 90,
  kCoordinateAccessCursorFetchResult = 91,
  kCoordinateAccessCursorCloseRequest = 92,
  kCoordinateAccessCursorCloseResult = 93,
  kCoordinateInsertRequest = 94,
  kCoordinateInsertResult = 95,
  kCoordinateUpdateRequest = 96,
  kCoordinateUpdateResult = 97,
  kCoordinateDeleteRequest = 98,
  kCoordinateDeleteResult = 99,
  kCoordinateMergeRequest = 100,
  kCoordinateMergeResult = 101,
  kCoordinateTableTruncateRequest = 102,
  kCoordinateTableTruncateResult = 103,
  kCoordinateTableAnalyzeRequest = 104,
  kCoordinateTableAnalyzeResult = 105,
  kCoordinateBulkImportStreamRequest = 106,
  kCoordinateBulkImportStreamResult = 107,
  kCoordinateBulkExportStreamRequest = 108,
  kCoordinateBulkExportStreamResult = 109,
  kCoordinateStatementBatchRequest = 110,
  kCoordinateStatementBatchResult = 111,
  kCoordinateAtomicCasRequest = 112,
  kCoordinateAtomicCasResult = 113,
  kCoordinateAtomicRmwRequest = 114,
  kCoordinateAtomicRmwResult = 115,
  kCoordinateAdvisoryLockRequest = 116,
  kCoordinateAdvisoryLockResult = 117,
  kCoordinateAdvisoryLockReleaseRequest = 118,
  kCoordinateAdvisoryLockReleaseResult = 119,
  kCoordinateFunctionCallRequest = 120,
  kCoordinateFunctionCallResult = 121,
  kCoordinateOperatorCallRequest = 122,
  kCoordinateOperatorCallResult = 123,
  kCoordinateCastRequest = 124,
  kCoordinateCastResult = 125,
  kCoordinateCompareRequest = 126,
  kCoordinateCompareResult = 127,
  kCoordinateDomainOperationRequest = 128,
  kCoordinateDomainOperationResult = 129,
  kCoordinateUdrInvokeRequest = 130,
  kCoordinateUdrInvokeResult = 131,
  kCoordinateProcedureInvokeRequest = 132,
  kCoordinateProcedureInvokeResult = 133,
  kCoordinateFunctionInvokeRequest = 134,
  kCoordinateFunctionInvokeResult = 135,
  kCoordinateAggregateInvokeRequest = 136,
  kCoordinateAggregateInvokeResult = 137,
  kCoordinateSequenceNextvalRequest = 138,
  kCoordinateSequenceNextvalResult = 139,
  kCoordinateSequenceCurrvalRequest = 140,
  kCoordinateSequenceCurrvalResult = 141,
  kCoordinateSequenceSetvalRequest = 142,
  kCoordinateSequenceSetvalResult = 143,
  kCoordinateQueryNumericRequest = 144,
  kCoordinateQueryNumericResult = 145,
  kCoordinateAdvancedDatatypeFamilyRequest = 146,
  kCoordinateAdvancedDatatypeFamilyResult = 147,
  kCoordinateProjectRequest = 148,
  kCoordinateProjectResult = 149,
  kCoordinateCatalogIntrospectRequest = 268,
  kCoordinateCatalogIntrospectResult = 269,
  kCoordinateKvStructuredReadRequest = 162,
  kCoordinateKvStructuredReadResult = 163,
  kCoordinateKvStructuredMutateRequest = 164,
  kCoordinateKvStructuredMutateResult = 165,
  kCoordinateKvStructuredScanRequest = 166,
  kCoordinateKvStructuredScanResult = 167,
  kCoordinateKvStructuredStreamReadRequest = 168,
  kCoordinateKvStructuredStreamReadResult = 169,
  kCoordinateKvStructuredStreamAppendRequest = 170,
  kCoordinateKvStructuredStreamAppendResult = 171,
  kCoordinateKvStructuredTimeseriesRequest = 172,
  kCoordinateKvStructuredTimeseriesResult = 173,
  kCoordinateSystemConfigSetRequest = 174,
  kCoordinateSystemConfigSetResult = 175,
  kCoordinateDdlCreateDomainRequest = 176,
  kCoordinateDdlCreateDomainResult = 177,
  kCoordinateDdlCreateSchemaRequest = 178,
  kCoordinateDdlCreateSchemaResult = 179,
  kCoordinateDdlCreateTableRequest = 180,
  kCoordinateDdlCreateTableResult = 181,
  kCoordinateDdlCreateIndexRequest = 182,
  kCoordinateDdlCreateIndexResult = 183,
  kCoordinateDdlDropIndexRequest = 184,
  kCoordinateDdlDropIndexResult = 185,
  kCoordinateDdlAlterDomainRequest = 186,
  kCoordinateDdlAlterDomainResult = 187,
  kCoordinateDdlCreateViewRequest = 188,
  kCoordinateDdlCreateViewResult = 189,
  kCoordinateDdlCreatePublicationRequest = 538,
  kCoordinateDdlCreatePublicationResult = 539,
  kCoordinateDdlAlterPublicationRequest = 540,
  kCoordinateDdlAlterPublicationResult = 541,
  kCoordinateDdlDropPublicationRequest = 542,
  kCoordinateDdlDropPublicationResult = 543,
  kCoordinateDdlCreateSubscriptionRequest = 544,
  kCoordinateDdlCreateSubscriptionResult = 545,
  kCoordinateDdlAlterSubscriptionRequest = 546,
  kCoordinateDdlAlterSubscriptionResult = 547,
  kCoordinateDdlDropSubscriptionRequest = 548,
  kCoordinateDdlDropSubscriptionResult = 549,
  kCoordinateDdlCreateOperatorRequest = 550,
  kCoordinateDdlCreateOperatorResult = 551,
  kCoordinateDdlDropOperatorRequest = 552,
  kCoordinateDdlDropOperatorResult = 553,
  kCoordinateDdlCreateOperatorClassRequest = 554,
  kCoordinateDdlCreateOperatorClassResult = 555,
  kCoordinateDdlDropOperatorClassRequest = 556,
  kCoordinateDdlDropOperatorClassResult = 557,
  kCoordinateDdlCreateOperatorFamilyRequest = 558,
  kCoordinateDdlCreateOperatorFamilyResult = 559,
  kCoordinateDdlAlterOperatorFamilyRequest = 560,
  kCoordinateDdlAlterOperatorFamilyResult = 561,
  kCoordinateDdlDropOperatorFamilyRequest = 562,
  kCoordinateDdlDropOperatorFamilyResult = 563,
  kCoordinateDdlCreateExtensionRequest = 574,
  kCoordinateDdlCreateExtensionResult = 575,
  kCoordinateDdlAlterExtensionRequest = 576,
  kCoordinateDdlAlterExtensionResult = 577,
  kCoordinateDdlDropExtensionRequest = 578,
  kCoordinateDdlDropExtensionResult = 579,
  kCoordinateClusterCreatePlacementPolicyRequest = 586,
  kCoordinateClusterCreatePlacementPolicyResult = 587,
  kCoordinateClusterAlterPlacementPolicyRequest = 588,
  kCoordinateClusterAlterPlacementPolicyResult = 589,
  kCoordinateClusterDropPlacementPolicyRequest = 590,
  kCoordinateClusterDropPlacementPolicyResult = 591,
  kCoordinateVersionedBranchCreateRequest = 608,
  kCoordinateVersionedBranchCreateResult = 609,
  kCoordinateVersionedBranchDeleteRequest = 610,
  kCoordinateVersionedBranchDeleteResult = 611,
  kCoordinateVersionedDiffRequest = 612,
  kCoordinateVersionedDiffResult = 613,
  kCoordinateVersionedTagRequest = 614,
  kCoordinateVersionedTagResult = 615,
  kCoordinateVersionedRevertRequest = 616,
  kCoordinateVersionedRevertResult = 617,
  kCoordinateVersionedResetRequest = 618,
  kCoordinateVersionedResetResult = 619,
  kCoordinateBitemporalAsOfRequest = 662,
  kCoordinateBitemporalAsOfResult = 663,
  kCoordinateVerifiableHistoryProveRequest = 654,
  kCoordinateVerifiableHistoryProveResult = 655,
  kCoordinateVerifyProofDescriptorRequest = 664,
  kCoordinateVerifyProofDescriptorResult = 665,
  kCoordinateVersionedMergeRequest = 656,
  kCoordinateVersionedMergeResult = 657,
  kCoordinateVersionedHashReadRequest = 658,
  kCoordinateVersionedHashReadResult = 659,
  kCoordinateVersionedStatusReadRequest = 660,
  kCoordinateVersionedStatusReadResult = 661,
  kCoordinateAccelLlvmPolicySetRequest = 620,
  kCoordinateAccelLlvmPolicySetResult = 621,
  kCoordinateAccelLlvmCompileRequest = 622,
  kCoordinateAccelLlvmCompileResult = 623,
  kCoordinateAccelLlvmInspectRequest = 624,
  kCoordinateAccelLlvmInspectResult = 625,
  kCoordinateDdlDropCastRequest = 566,
  kCoordinateDdlDropCastResult = 567,
  kCoordinateDdlCreateMaterializedViewRequest = 312,
  kCoordinateDdlCreateMaterializedViewResult = 313,
  kCoordinateDdlAlterViewRequest = 190,
  kCoordinateDdlAlterViewResult = 191,
  kCoordinateDdlDropViewRequest = 192,
  kCoordinateDdlDropViewResult = 193,
  kCoordinateDdlRefreshMaterializedViewRequest = 268,
  kCoordinateDdlRefreshMaterializedViewResult = 269,
  kCoordinateDdlDropMaterializedViewRequest = 306,
  kCoordinateDdlDropMaterializedViewResult = 307,
  kCoordinateDdlCreateTypeRequest = 300,
  kCoordinateDdlCreateTypeResult = 301,
  kCoordinateDdlAlterTypeRequest = 302,
  kCoordinateDdlAlterTypeResult = 303,
  kCoordinateDdlDropTypeRequest = 304,
  kCoordinateDdlDropTypeResult = 305,
  kCoordinateDdlCreateTableAsQueryWithDataRequest = 330,
  kCoordinateDdlCreateTableAsQueryWithDataResult = 331,
  kCoordinateDdlCreateTableAsQueryWithNoDataRequest = 332,
  kCoordinateDdlCreateTableAsQueryWithNoDataResult = 333,
  kCoordinateDdlDropTableRequest = 334,
  kCoordinateDdlDropTableResult = 335,
  kCoordinateDdlCreateTriggerRequest = 194,
  kCoordinateDdlCreateTriggerResult = 195,
  kCoordinateDdlAlterTriggerRequest = 196,
  kCoordinateDdlAlterTriggerResult = 197,
  kCoordinateDdlDropTriggerRequest = 198,
  kCoordinateDdlDropTriggerResult = 199,
  kCoordinateDdlCreateProcedureRequest = 200,
  kCoordinateDdlCreateProcedureResult = 201,
  kCoordinateDdlAlterProcedureRequest = 202,
  kCoordinateDdlAlterProcedureResult = 203,
  kCoordinateDdlDropProcedureRequest = 204,
  kCoordinateDdlDropProcedureResult = 205,
  kCoordinateDdlCreateFunctionRequest = 206,
  kCoordinateDdlCreateFunctionResult = 207,
  kCoordinateDdlAlterFunctionRequest = 208,
  kCoordinateDdlAlterFunctionResult = 209,
  kCoordinateDdlDropFunctionRequest = 210,
  kCoordinateDdlDropFunctionResult = 211,
  kCoordinateDdlCreatePackageRequest = 212,
  kCoordinateDdlCreatePackageResult = 213,
  kCoordinateDdlCreateSynonymRequest = 214,
  kCoordinateDdlCreateSynonymResult = 215,
  kCoordinateDdlCreateForeignTableRequest = 216,
  kCoordinateDdlCreateForeignTableResult = 217,
  kCoordinateDdlCreateFdwRequest = 326,
  kCoordinateDdlCreateFdwResult = 327,
  kCoordinateDdlDropFdwRequest = 328,
  kCoordinateDdlDropFdwResult = 329,
  kCoordinateDdlDropForeignTableRequest = 324,
  kCoordinateDdlDropForeignTableResult = 325,
  kCoordinateDdlDropSynonymRequest = 320,
  kCoordinateDdlDropSynonymResult = 321,
  kCoordinateDdlDropPackageRequest = 308,
  kCoordinateDdlDropPackageResult = 309,
  kCoordinateDdlAlterPackageRequest = 310,
  kCoordinateDdlAlterPackageResult = 311,
  kCoordinateDdlAlterSequenceRequest = 314,
  kCoordinateDdlAlterSequenceResult = 315,
  kCoordinateDdlDropSequenceRequest = 316,
  kCoordinateDdlDropSequenceResult = 317,
  kCoordinateDdlCreateTemporaryTableRequest = 214,
  kCoordinateDdlCreateTemporaryTableResult = 215,
  kCoordinateDdlDropTemporaryTableRequest = 216,
  kCoordinateDdlDropTemporaryTableResult = 217,
  kCoordinateDdlCreateOrReplaceSrsRequest = 220,
  kCoordinateDdlDropSrsRequest = 222,
  kCoordinateDdlCreateOrReplaceSrsResult = 221,
  kCoordinateDdlDropSrsResult = 223,
  kCoordinateDdlCreateRewriteRuleRequest = 224,
  kCoordinateDdlCreateRewriteRuleResult = 225,
  kCoordinateDdlAlterRewriteRuleRequest = 226,
  kCoordinateDdlAlterRewriteRuleResult = 227,
  kCoordinateDdlDropRewriteRuleRequest = 228,
  kCoordinateDdlDropRewriteRuleResult = 229,
  kCoordinateDdlValidateConstraintRequest = 230,
  kCoordinateDdlValidateConstraintResult = 231,
  kCoordinateSecurityCreatePrivilegeTemplateRequest = 232,
  kCoordinateSecurityCreatePrivilegeTemplateResult = 233,
  kCoordinateSecurityCreateUserRequest = 330,
  kCoordinateSecurityCreateUserResult = 331,
  kCoordinateSecurityAlterUserRequest = 340,
  kCoordinateSecurityAlterUserResult = 341,
  kCoordinateSecurityCreateRoleRequest = 342,
  kCoordinateSecurityCreateRoleResult = 343,
  kCoordinateSecurityCreatePolicyRequest = 346,
  kCoordinateSecurityCreatePolicyResult = 347,
  kCoordinateSecurityDropPolicyRequest = 348,
  kCoordinateSecurityDropPolicyResult = 349,
  kCoordinateSecurityAlterRoleRequest = 350,
  kCoordinateSecurityAlterRoleResult = 351,
  kCoordinateSecurityDropRoleRequest = 344,
  kCoordinateSecurityDropRoleResult = 345,
  kCoordinateSecurityAlterPrivilegeTemplateRequest = 234,
  kCoordinateSecurityAlterPrivilegeTemplateResult = 235,
  kCoordinateSecurityDropPrivilegeTemplateRequest = 236,
  kCoordinateSecurityDropPrivilegeTemplateResult = 237,
  kCoordinateDatabaseCreateTemplateCloneRequest = 238,
  kCoordinateDatabaseCreateTemplateCloneResult = 239,
  kCoordinateDdlCreateAggregateRequest = 240,
  kCoordinateDdlCreateAggregateResult = 241,
  kCoordinateDdlAlterAggregateRequest = 242,
  kCoordinateDdlAlterAggregateResult = 243,
  kCoordinateDdlDropAggregateRequest = 244,
  kCoordinateDdlDropAggregateResult = 245,
  kCoordinateDdlPurgeSystemHistoryRequest = 246,
  kCoordinateDdlPurgeSystemHistoryResult = 247,
  kCoordinateDdlSetIndexOptimizerEligibilityRequest = 248,
  kCoordinateDdlSetIndexOptimizerEligibilityResult = 249,
  kCoordinateDdlSetTableTypeEnforcementRequest = 250,
  kCoordinateDdlSetTableTypeEnforcementResult = 251,
  kCoordinateDatabaseSerializeLogicalSnapshotRequest = 252,
  kCoordinateDatabaseSerializeLogicalSnapshotResult = 253,
  kCoordinateDatabaseDeserializeLogicalSnapshotRequest = 254,
  kCoordinateDatabaseDeserializeLogicalSnapshotResult = 255,
  kCoordinateDdlCreateMacroRequest = 256,
  kCoordinateDdlCreateMacroResult = 257,
  kCoordinateDdlCreateDictionaryRequest = 264,
  kCoordinateDdlCreateDictionaryResult = 265,
  kCoordinateDdlDropDictionaryRequest = 266,
  kCoordinateDdlDropDictionaryResult = 267,
  kCoordinateDdlAlterDictionaryRequest = 270,
  kCoordinateDdlAlterDictionaryResult = 271,
  kCoordinateDdlCreateContinuousViewRequest = 272,
  kCoordinateDdlCreateContinuousViewResult = 273,
  kCoordinateDdlAlterContinuousViewRequest = 274,
  kCoordinateDdlAlterContinuousViewResult = 275,
  kCoordinateDdlDropContinuousViewRequest = 276,
  kCoordinateDdlDropContinuousViewResult = 277,
  kCoordinateDmlAsyncInsertSubmitRequest = 278,
  kCoordinateDmlAsyncInsertSubmitResult = 279,
  kCoordinateDmlAsyncInsertStatusRequest = 280,
  kCoordinateDmlAsyncInsertStatusResult = 281,
  kCoordinateDmlAsyncInsertCancelRequest = 282,
  kCoordinateDmlAsyncInsertCancelResult = 283,
  kCoordinateDmlCounterAddRequest = 286,
  kCoordinateDmlCounterAddResult = 287,
  kCoordinateDmlConditionalMutateRequest = 284,
  kCoordinateDmlConditionalMutateResult = 285,
  kCoordinateDmlTimeseriesSchemaWriteRequest = 288,
  kCoordinateDmlTimeseriesSchemaWriteResult = 289,
  kCoordinateDdlTimeseriesSeriesCardinalityPolicyRequest = 290,
  kCoordinateDdlTimeseriesSeriesCardinalityPolicyResult = 291,
  kCoordinateDdlCreateTimeseriesValueCacheRequest = 292,
  kCoordinateDdlCreateTimeseriesValueCacheResult = 293,
  kCoordinateDdlAlterTimeseriesValueCacheRequest = 294,
  kCoordinateDdlAlterTimeseriesValueCacheResult = 295,
  kCoordinateDdlDropTimeseriesValueCacheRequest = 296,
  kCoordinateDdlDropTimeseriesValueCacheResult = 297,
  kCoordinateDdlDropMacroRequest = 258,
  kCoordinateDdlDropMacroResult = 259,
  kCoordinateAdminRegisterExternalRelationResolverRequest = 260,
  kCoordinateAdminRegisterExternalRelationResolverResult = 261,
  kCoordinateAdminUnregisterExternalRelationResolverRequest = 262,
  kCoordinateAdminUnregisterExternalRelationResolverResult = 263,
  kCoordinateDdlRenameObjectVectorRequest = 218,
  kCoordinateDdlRenameObjectVectorResult = 219,
  kCoordinateDdlRenameObjectRequest = 666,
  kCoordinateDdlRenameObjectResult = 667,
  kCoordinateAggregateRequest = 150,
  kCoordinateAggregateResult = 151,
  kCoordinateGroupRequest = 152,
  kCoordinateGroupResult = 153,
  kCoordinateSecurityCreateGroupMappingRequest = 352,
  kCoordinateSecurityCreateGroupMappingResult = 353,
  kCoordinateSecurityDropGroupMappingRequest = 354,
  kCoordinateSecurityDropGroupMappingResult = 355,
  kCoordinateSecurityGrantRequest = 356,
  kCoordinateSecurityGrantResult = 357,
  kCoordinateSecurityRevokeRequest = 358,
  kCoordinateSecurityRevokeResult = 359,
  kCoordinateSecurityAlterPolicyRequest = 360,
  kCoordinateSecurityAlterPolicyResult = 361,
  kCoordinateSecurityDropUserRequest = 362,
  kCoordinateSecurityDropUserResult = 363,
  kCoordinateSecurityAuthenticateRequest = 364,
  kCoordinateSecurityAuthenticateResult = 365,
  kCoordinateSecurityDeauthenticateRequest = 366,
  kCoordinateSecurityDeauthenticateResult = 367,
  kSessionRoleSwitchRequest = 368,
  kSessionRoleSwitchResult = 369,
  kSessionSettingSetRequest = 370,
  kSessionSettingSetResult = 371,
  kSessionSettingResetRequest = 372,
  kSessionSettingResetResult = 373,
  kSessionSettingGetRequest = 374,
  kSessionSettingGetResult = 375,
  kSessionDefaultQualifierSetRequest = 376,
  kSessionDefaultQualifierSetResult = 377,
  kSessionDiscardRequest = 378,
  kSessionDiscardResult = 379,
  kSessionSnapshotHandleRequest = 380,
  kSessionSnapshotHandleResult = 381,
  kContextSetRequest = 382,
  kContextSetResult = 383,
  kContextUnsetRequest = 384,
  kContextUnsetResult = 385,
  kContextGetRequest = 386,
  kContextGetResult = 387,
  kStmtPrepareRequest = 388,
  kStmtPrepareResult = 389,
  kStmtExecuteDirectRequest = 390,
  kStmtExecuteDirectResult = 391,
  kStmtFreeRequest = 392,
  kStmtFreeResult = 393,
  kStmtCancelRequest = 394,
  kStmtCancelResult = 395,
  kParameterBindRequest = 396,
  kParameterBindResult = 397,
  kResultPageRequest = 398,
  kResultPageResult = 399,
  kQueryExplainRequest = 402,
  kQueryExplainResult = 403,
  kNameResolveRequest = 404,
  kNameResolveResult = 405,
  kParseTextRequest = 406,
  kParseTextResult = 407,
  kCatalogEpochCheckRequest = 408,
  kCatalogEpochCheckResult = 409,
  kDatabaseAttachRequest = 410,
  kDatabaseAttachResult = 411,
  kQueryNarrowBindingIssueRequest = 694,
  kQueryNarrowBindingIssueResult = 695,
  kContextualTextLiteralProfileIssueRequest = 698,
  kContextualTextLiteralProfileIssueResult = 699,
  kBulkImportStreamChunk = 702,
  kBulkImportStreamChunkAck = 703,
  kBulkImportStreamSeal = 704,
  kBulkImportStreamSealAck = 705,
  kBulkImportStreamBind = 706,
  kBulkImportStreamBindAck = 707,
  kCoordinateDmlUpdateRowsBindRequest = 708,
  kCoordinateDmlUpdateRowsBindResult = 709,
  kCoordinateDmlPlanImportRowsBindRequest = 710,
  kCoordinateDmlPlanImportRowsBindResult = 711,
  kStmtPrepareBindRequest = 712,
  kStmtPrepareBindResult = 713,
  kStmtFreeBindRequest = 714,
  kStmtFreeBindResult = 715,
  kStmtExecuteDirectBindRequest = 716,
  kStmtExecuteDirectBindResult = 717,
  kStmtExecuteRequest = 718,
  kStmtExecuteResult = 719,
  kStmtCancelBindRequest = 720,
  kStmtCancelBindResult = 721,
  kParameterBindPrivateRequest = 722,
  kParameterBindPrivateResult = 723,
  kQueryExplainBindRequest = 724,
  kQueryExplainBindResult = 725,
  kNameResolveBindRequest = 726,
  kNameResolveBindResult = 727,
  kOptimizerStatsReadRequest = 728,
  kOptimizerStatsReadResult = 729,
  kOptimizerStatsDropRequest = 730,
  kOptimizerStatsDropResult = 731,
  kParseTextBindRequest = 732,
  kParseTextBindResult = 733,
  kCatalogEpochCheckBindRequest = 734,
  kCatalogEpochCheckBindResult = 735,
  kDatabaseAttachBindRequest = 736,
  kDatabaseAttachBindResult = 737,
  kSourceArtifactRetainRequest = 738,
  kSourceArtifactRetainResult = 739,
  kDdlCreateSchemaRecoveryRequest = 740,
  kDdlCreateSchemaRecoveryResult = 741,
  kSecurityAlterPolicyBindRequest = 742,
  kCoordinateDmlDeleteRowsBindRequest = 744,
  kCoordinateDmlDeleteRowsBindResult = 745,
  kSecurityAlterPolicyBindResult = 743,
  // SB_CREATE_DETACHED_SBPS_WIRE (owner 2026-12-20): the detached create's own request types (not an SBLR opcode, not a session
  // statement); layouts in wire/parser_server_ipc/create_database_detached_codec.hpp.
  kCreatePlanNamesRequest = 746,
  kCreatePlanNamesResult = 747,
  kCreateDatabaseDetachedRequest = 748,
  kCreateDatabaseDetachedResult = 749,
  kCoordinateSortRequest = 154,
  kCoordinateSortResult = 155,
  kCoordinateLimitRequest = 156,
  kCoordinateLimitResult = 157,
  kCoordinateWindowRequest = 158,
  kCoordinateWindowResult = 159,
  kCoordinateReturnResultSetRequest = 160,
  kCoordinateReturnResultSetResult = 161,
  kDiagnostic = 60,
  kPing = 70,
  kPong = 71,
  kDisconnectNotice = 74,
  kEventSubscribeRequest = 80,
  kEventSubscribeResult = 81,
  kEventUnsubscribeRequest = 82,
  kEventUnsubscribeResult = 83,
  kEventNotification = 84,
  kEventAck = 85,
  kEventBackpressure = 86,
  kEventSubscriptionInvalidate = 87,
  kEventChannelClosed = 88,
};

struct FrameHeader {
  std::uint16_t protocol_major = kProtocolMajor;
  std::uint16_t protocol_minor = kProtocolMinor;
  std::uint16_t message_type = 0;
  std::uint32_t flags = 0;
  std::uint32_t payload_schema_id = 0;
  std::uint32_t payload_len = 0;
  std::uint32_t header_crc32c = 0;
  std::uint32_t payload_crc32c = 0;
  std::uint64_t stream_id = 0;
  std::uint64_t sequence_number = 1;
  std::array<std::uint8_t, 16> request_uuid{};
  std::array<std::uint8_t, 16> connection_uuid{};
  std::array<std::uint8_t, 16> session_uuid{};
};

struct Frame {
  FrameHeader header;
  std::vector<std::uint8_t> payload;
};

struct DecodeResult {
  std::optional<Frame> frame;
  std::vector<ServerDiagnostic> diagnostics;
  bool ok() const { return diagnostics.empty() && frame.has_value(); }
};

struct ChunkAssemblyResult {
  std::optional<Frame> frame;
  std::vector<ServerDiagnostic> diagnostics;
  bool ok() const { return diagnostics.empty() && frame.has_value(); }
};

struct HelloRequest {
  std::array<std::uint8_t, 16> parser_instance_uuid{};
  std::array<std::uint8_t, 16> parser_package_uuid{};
  std::array<std::uint8_t, 16> parser_family_uuid{};
  std::array<std::uint8_t, 16> dialect_profile_uuid{};
  std::uint32_t parser_api_major = 0;
  std::uint32_t parser_api_minor = 0;
  std::string protocol;
  std::string profile_id;
  std::string bundle_contract_id;
  std::array<std::uint8_t, 32> resource_bundle_hash{};
  std::array<std::uint8_t, 16> launch_uuid{};
  std::array<std::uint8_t, 16> listener_uuid{};
  std::uint64_t launch_generation = 0;
  std::array<std::uint8_t, 32> capability_bitmap{};
};

struct HelloAccept {
  std::array<std::uint8_t, 16> server_uuid{};
  std::array<std::uint8_t, 16> channel_uuid{};
  std::uint16_t protocol_minor = kProtocolMinor;
  std::uint32_t max_frame_bytes = 0;
  std::uint32_t max_streams = 0;
  std::array<std::uint8_t, 32> accepted_capability_bitmap{};
  std::uint64_t server_policy_generation = 1;
  std::array<std::uint8_t, 16> registry_snapshot_uuid{};
  std::uint32_t heartbeat_interval_ms = 30000;
};

std::uint32_t Crc32c(const std::uint8_t* data, std::size_t size);
std::array<std::uint8_t, 16> MakeUuidV7Bytes();
bool IsZeroUuid(const std::array<std::uint8_t, 16>& uuid);
bool IsKnownMessageType(std::uint16_t message_type);
bool HasUnknownCapabilityBits(const std::array<std::uint8_t, 32>& capability_bitmap);

std::vector<std::uint8_t> EncodeFrame(const FrameHeader& header,
                                      const std::vector<std::uint8_t>& payload);
std::vector<std::vector<std::uint8_t>> EncodeFrameSequence(
    const FrameHeader& header,
    const std::vector<std::uint8_t>& payload,
    std::uint64_t max_payload_bytes);
DecodeResult DecodeFrameBytes(const std::vector<std::uint8_t>& bytes,
                              std::uint32_t max_payload_bytes);
ChunkAssemblyResult AssembleDecodedChunkSequence(const std::vector<Frame>& chunks,
                                                 std::uint64_t max_total_payload_bytes);
std::optional<std::uint32_t> PayloadLengthFromHeader(const std::vector<std::uint8_t>& header_bytes);

std::vector<std::uint8_t> EncodeMessageVectorSet(
    const std::vector<ServerDiagnostic>& diagnostics,
    const std::array<std::uint8_t, 16>& request_uuid);
// SB_SBMV_TYPED_UUID_FIELDS: as above, plus the registered typed UUID fields (type 5) when the peer is a native session (see sbps.cpp).
std::vector<std::uint8_t> EncodeMessageVectorSet(
    const std::vector<ServerDiagnostic>& diagnostics,
    const std::array<std::uint8_t, 16>& request_uuid,
    bool typed_uuid_peer);
std::vector<std::string> DecodeMessageVectorDiagnosticCodes(const std::vector<std::uint8_t>& payload);

std::vector<std::uint8_t> EncodeHelloRequestForTest();
std::optional<HelloRequest> DecodeHelloRequest(const std::vector<std::uint8_t>& payload);
std::vector<std::uint8_t> EncodeHelloAccept(const HelloAccept& accept);
bool IsBuiltInTestHello(const HelloRequest& hello);

ServerDiagnostic IpcDiagnostic(std::string code,
                               std::string key,
                               std::string safe_message,
                               std::vector<ServerDiagnosticField> fields = {});

}  // namespace scratchbird::server::sbps
